#include <QtTest>

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>

#include <algorithm>

#include "app/AppPaths.hpp"
#include "catalog/CatalogDatabase.hpp"
#include "catalog/CatalogStore.hpp"
#include "profiles/ContentPolicy.hpp"
#include "remote/MediaApi.hpp"
#include "remote/RemoteSync.hpp"
#include "MockMediaApi.hpp"

// The catalog side of media servers: migration 9, the two dialects of the
// `/api/v1` contract, and `RemoteSync` against a real HTTP server in this
// process. No window.
namespace
{
const QString kServer = QStringLiteral("2f1c6b0e-9a7d-4c55-8e31-0d6f2b9a4c11");

QStringList gLogLines;

void captureLog(QtMsgType, const QMessageLogContext &, const QString &message)
{
    gLogLines.push_back(message);
}

[[nodiscard]] QByteArray fileBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

[[nodiscard]] int scalar(const QString &catalog, const QString &sql)
{
    const QString name = QStringLiteral("remote-sync-probe");
    int value = -1;
    {
        QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        database.setDatabaseName(catalog);
        if (database.open()) {
            QSqlQuery query(database);
            if (query.exec(sql) && query.next()) {
                value = query.value(0).toInt();
            }
        }
    }
    QSqlDatabase::removeDatabase(name);
    return value;
}

/// Runs `sql` on its own connection, as another program on the catalog would.
[[nodiscard]] bool execute(const QString &catalog, const QString &sql)
{
    const QString name = QStringLiteral("remote-sync-writer");
    bool done = false;
    {
        QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        database.setDatabaseName(catalog);
        done = database.open() && QSqlQuery(database).exec(sql);
    }
    QSqlDatabase::removeDatabase(name);
    return done;
}
}

class RemoteSyncTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    std::unique_ptr<CatalogStore> m_store;
    std::unique_ptr<RemoteSync> m_sync;
    QString m_artwork;
    QString m_profileId{QStringLiteral("local-main")};

    void reset()
    {
        m_sync.reset();
        m_store.reset();
        QDir(m_dir.path()).removeRecursively();
        QDir().mkpath(m_dir.path());
        AppPaths::setRuntimeRoot(m_dir.path());
        AppPaths::ensureDirectories();
        CatalogDatabase(AppPaths::catalogFile()).migrate({m_profileId});
        m_store = std::make_unique<CatalogStore>(AppPaths::catalogFile());
        m_artwork = AppPaths::remoteArtworkDirectory();
        m_store->setRemoteArtworkDirectory(m_artwork);
        m_sync = std::make_unique<RemoteSync>([this]() -> CatalogStore & { return *m_store; },
                                              m_artwork);
        m_sync->setTimeoutsForTest(2'000, 50);
        (void)m_store->registerRoots(LibraryRootPaths{.movies = {}, .tvShows = {}, .servers = {kServer}});
    }

    /// A server's progress entry for m-1, an hour old.
    [[nodiscard]] static QJsonObject anHourAgo(qint64 positionMs)
    {
        return QJsonObject{
            {QStringLiteral("id"), QStringLiteral("m-1")},
            {QStringLiteral("position_ms"), positionMs},
            {QStringLiteral("duration_ms"), 5'400'000},
            {QStringLiteral("watched"), false},
            {QStringLiteral("updated_at"),
             QDateTime::currentDateTimeUtc().addSecs(-3600).toString(Qt::ISODateWithMs)}};
    }

    [[nodiscard]] static qint64 serverPosition(const MockMediaApi &api, const QString &remoteId)
    {
        return api.watch.value(QStringLiteral("srv-main"))
            .value(remoteId)
            .value(QStringLiteral("position_ms"))
            .toInteger();
    }

    /// Counts the clears of watch history that cover the test's server.
    [[nodiscard]] static QString clearRecords()
    {
        return QStringLiteral("SELECT count(*) FROM watch_history_cleared WHERE library_root_id = '%1'")
            .arg(kServer);
    }

    [[nodiscard]] RemoteEndpoint endpoint(const MockMediaApi &api) const
    {
        return RemoteEndpoint{.serverId = kServer,
                              .baseUrl = QUrl(api.baseUrl()),
                              .token = api.token};
    }

    /// Runs one sync to its end and returns how it ended.
    QVariantMap syncOnce(const RemoteEndpoint &target)
    {
        QSignalSpy finished(m_sync.get(), &RemoteSync::syncFinished);
        m_sync->sync(target, {LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}});
        if (!finished.wait(15'000)) {
            return {};
        }
        return finished.constLast().at(1).toMap();
    }

    [[nodiscard]] QVector<MediaItem> projection()
    {
        return m_store->projection(m_store->knownRoots(), m_profileId);
    }

    [[nodiscard]] std::optional<MediaItem> item(const QString &remoteId)
    {
        for (const MediaItem &candidate : projection()) {
            if (candidate.remoteId == remoteId) {
                return candidate;
            }
        }
        return std::nullopt;
    }

    // Whether the catalog records the server as there at its last sync.
    [[nodiscard]] static int rootAvailable()
    {
        return scalar(AppPaths::catalogFile(),
                      QStringLiteral("SELECT available FROM library_roots WHERE id = '%1'").arg(kServer));
    }

    // `rootAvailable` once the push under way has ended, or -1 when the
    // push, or the sync asked for after it, does not end. A sync asked for
    // now starts only once the push has ended (it waits behind a push still
    // running), so its first request, held here, comes after the push's end
    // and before that sync records anything. The sync then ends as the
    // server answers it.
    [[nodiscard]] int rootAvailableOnceThePushEnds(MockMediaApi &api)
    {
        api.hold = [](const server::HttpRequest &request) {
            return request.path == QLatin1String("/api/v1/capabilities");
        };
        QSignalSpy finished(m_sync.get(), &RemoteSync::syncFinished);
        m_sync->sync(endpoint(api), {LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}});
        const bool ended = QTest::qWaitFor([&api] { return api.heldCount() == 1; }, 5'000);
        const int available = rootAvailable();
        api.hold = {};
        api.answerHeld();
        return ended && (!finished.isEmpty() || finished.wait(15'000)) ? available : -1;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("HermesOS"));
        QCoreApplication::setApplicationName(QStringLiteral("MarqueeRemoteSyncTest"));
    }

    void init() { reset(); }

    void cleanupTestCase()
    {
        m_sync.reset();
        m_store.reset();
        AppPaths::clearRuntimeRoot();
    }

    // Migration 9 is forward-only and transactional: a catalog at version 8
    // keeps every row and gains the remote tables; a migration that fails
    // leaves the catalog at version 8 with its rows.
    void migrationNineKeepsStoredRows()
    {
        m_store.reset();
        m_sync.reset();
        const QString catalog = AppPaths::catalogFile();
        {
            CatalogStore store(catalog);
            const QVector<LibraryRoot> roots = store.registerRoots(QStringList{m_dir.path()});
            QVERIFY(!roots.isEmpty());
        }
        const QString name = QStringLiteral("migration-nine");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO media_items (id, library_root_id, relative_path, media_kind, title, "
                "sort_title, file_size, modified_at, discovered_at, updated_at) SELECT 'kept', id, "
                "'Kept/Kept.mkv', 'movie', 'Kept', 'kept', 1, '2026-01-01T00:00:00.000Z', "
                "'2026-01-01T00:00:00.000Z', '2026-01-01T00:00:00.000Z' FROM library_roots LIMIT 1")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO watch_progress (profile_id, media_id, position_ms, duration_ms, "
                "completed, updated_at) VALUES ('local-main', 'kept', 754000, 5400000, 0, "
                "'2026-01-01T00:00:00.000Z')")));
            // Back to a version 8 catalog: the remote tables and the record
            // of cleared histories did not exist.
            QVERIFY(query.exec(QStringLiteral("DROP TABLE watch_history_cleared")));
            QVERIFY(query.exec(QStringLiteral("DROP TABLE remote_sync")));
            QVERIFY(query.exec(QStringLiteral("DROP TABLE remote_titles")));
            // A table in the way makes migration 9 fail part-way.
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE remote_sync (server_id TEXT)")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version = 8")));
        }
        QSqlDatabase::removeDatabase(name);

        bool failed = false;
        try {
            CatalogDatabase(catalog).migrate({m_profileId});
        } catch (const std::exception &) {
            failed = true;
        }
        QVERIFY(failed);
        QCOMPARE(scalar(catalog, QStringLiteral("PRAGMA user_version")), 8);
        QCOMPARE(scalar(catalog, QStringLiteral(
                     "SELECT count(*) FROM sqlite_master WHERE name = 'remote_titles'")), 0);
        QCOMPARE(scalar(catalog, QStringLiteral("SELECT count(*) FROM media_items")), 1);

        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral("DROP TABLE remote_sync")));
        }
        QSqlDatabase::removeDatabase(name);

        CatalogDatabase(catalog).migrate({m_profileId});
        QCOMPARE(scalar(catalog, QStringLiteral("PRAGMA user_version")), 11);
        QCOMPARE(scalar(catalog, QStringLiteral("SELECT count(*) FROM media_items")), 1);
        QCOMPARE(scalar(catalog, QStringLiteral(
                     "SELECT position_ms FROM watch_progress WHERE media_id = 'kept'")), 754000);
        QCOMPARE(scalar(catalog, QStringLiteral(
                     "SELECT count(*) FROM sqlite_master WHERE name IN ('remote_titles', 'remote_sync')")), 2);
    }

    void readsBothDialects()
    {
        // Marquee's server.
        const RemoteTitle marquee = remote::parseTitle(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-1")},
            {QStringLiteral("kind"), QStringLiteral("episode")},
            {QStringLiteral("title"), QStringLiteral("Show")},
            {QStringLiteral("show_title"), QStringLiteral("Show")},
            {QStringLiteral("season"), 2},
            {QStringLiteral("episode"), 3},
            {QStringLiteral("size"), 99},
            {QStringLiteral("maturity_level"), 1}});
        QCOMPARE(marquee.showTitle, QStringLiteral("Show"));
        QCOMPARE(marquee.season, 2);
        QCOMPARE(marquee.episode, 3);
        QCOMPARE(marquee.size, 99);
        QCOMPARE(marquee.maturityLevel, 1);

        // Tape Machine: the show as an object, the size in bytes, the
        // maturity as a word, watch entries by `title_id`.
        const RemoteTitle tape = remote::parseTitle(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("e-2")},
            {QStringLiteral("kind"), QStringLiteral("episode")},
            {QStringLiteral("title"), QStringLiteral("Pilot")},
            {QStringLiteral("show"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Other")},
                                                 {QStringLiteral("year"), 2011}}},
            {QStringLiteral("season"), 1},
            {QStringLiteral("episode"), 1},
            {QStringLiteral("size_bytes"), 77},
            {QStringLiteral("maturity"), QStringLiteral("kids")}});
        QCOMPARE(tape.showTitle, QStringLiteral("Other"));
        QCOMPARE(tape.title, QStringLiteral("Other"));
        QCOMPARE(tape.showYear, 2011);
        QCOMPARE(tape.size, 77);
        QCOMPARE(tape.maturityLevel, 0);

        const QVector<remote::WatchEntry> entries = remote::parseWatchState(QJsonObject{
            {QStringLiteral("entries"),
             QJsonArray{QJsonObject{{QStringLiteral("title_id"), QStringLiteral("m-1")},
                                    {QStringLiteral("position_ms"), 1000},
                                    {QStringLiteral("updated_at"), QStringLiteral("2026-12-01T10:00:00Z")}}}}});
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().remoteId, QStringLiteral("m-1"));

        const std::optional<remote::Capabilities> restricted = remote::parseCapabilities(QJsonObject{
            {QStringLiteral("server"), QStringLiteral("tape-machine")},
            {QStringLiteral("cloud_library"), true},
            {QStringLiteral("scope"), QJsonObject{{QStringLiteral("restricted"), true},
                                                  {QStringLiteral("cloud"), false}}}});
        QVERIFY(restricted);
        QCOMPARE(restricted->kind, QStringLiteral("tape-machine"));
        QVERIFY(restricted->cloudLibrary);
        QVERIFY(restricted->restricted);

        QCOMPARE(remote::errorMessage(R"({"error":{"code":"x","message":"Tape says no"}})", 400),
                 QStringLiteral("Tape says no"));
        QCOMPARE(remote::errorMessage(R"({"error":"x","message":"Marquee says no"})", 400),
                 QStringLiteral("Marquee says no"));
        QCOMPARE(remote::errorMessage("<html>Moved</html>", 301),
                 QStringLiteral("The address redirects elsewhere (301), and Marquee does not follow it. "
                                "Check the server's address, and any sign-in in front of it."));

        const remote::CloudJob done = remote::parseCloudJob(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("j")},
            {QStringLiteral("state"), QStringLiteral("complete")},
            {QStringLiteral("active"), false},
            {QStringLiteral("progress"), 100}});
        QVERIFY(done.succeeded);
        QCOMPARE(done.progress, 1.0);
    }

    // A server older than the flags, and Tape Machine for each title, sends
    // no `available`; a server other than Tape Machine sends no
    // `library_available`. Neither absence keeps a title from playing.
    void aTitleOrCatalogWithoutTheFlagsIsAvailable()
    {
        const QJsonObject movie{{QStringLiteral("id"), QStringLiteral("m-1")},
                                {QStringLiteral("kind"), QStringLiteral("movie")},
                                {QStringLiteral("title"), QStringLiteral("Arrival")}};
        QVERIFY(remote::parseTitle(movie).available);
        QJsonObject away = movie;
        away.insert(QStringLiteral("available"), false);
        QVERIFY(!remote::parseTitle(away).available);

        const std::optional<RemoteCatalogPage> page = remote::parseCatalog(
            QJsonObject{{QStringLiteral("full"), true},
                        {QStringLiteral("titles"), QJsonArray{movie}}});
        QVERIFY(page);
        QVERIFY(page->libraryAvailable);
        QCOMPARE(page->titles.size(), 1);
        QVERIFY(page->titles.first().available);
        const std::optional<RemoteCatalogPage> unreadable = remote::parseCatalog(
            QJsonObject{{QStringLiteral("full"), true},
                        {QStringLiteral("library_available"), false},
                        {QStringLiteral("titles"), QJsonArray{movie}}});
        QVERIFY(unreadable);
        QVERIFY(!unreadable->libraryAvailable);
    }

    // Only an answer that reads as the contract counts: a page that merely
    // answers 200 is neither a server's capabilities nor its catalog.
    void refusesWhatIsNotTheContract()
    {
        QVERIFY(!remote::parseCapabilities(QJsonObject{}));
        QVERIFY(!remote::parseCapabilities(QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")}}));
        QVERIFY(remote::parseCapabilities(
            QJsonObject{{QStringLiteral("server"), QStringLiteral("marquee-server")}}));

        QVERIFY(!remote::parseCatalog(QJsonObject{}));
        QVERIFY(!remote::parseCatalog(QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")}}));
        QVERIFY(!remote::parseCatalog(QJsonObject{{QStringLiteral("full"), true},
                                                  {QStringLiteral("titles"), QStringLiteral("none")}}));
        const std::optional<RemoteCatalogPage> empty = remote::parseCatalog(
            QJsonObject{{QStringLiteral("full"), true}, {QStringLiteral("titles"), QJsonArray()}});
        QVERIFY(empty);
        QVERIFY(empty->full);
        QVERIFY(empty->titles.isEmpty());
    }

    // Each track is fetched in a form its server delivers: its own format
    // when that is SRT or WebVTT, else the WebVTT conversion. Marquee's
    // server serves `.srt` only for an SRT file.
    void subtitlesAreFetchedInAFormTheServerDelivers()
    {
        const QVector<remote::Subtitle> marquee = remote::parseSubtitles(QJsonObject{
            {QStringLiteral("subtitles"),
             QJsonArray{QJsonObject{{QStringLiteral("index"), 0},
                                    {QStringLiteral("language"), QStringLiteral("en")},
                                    {QStringLiteral("format"), QStringLiteral("srt")},
                                    {QStringLiteral("vtt"), QStringLiteral("0.vtt")}},
                        QJsonObject{{QStringLiteral("index"), 1},
                                    {QStringLiteral("language"), QStringLiteral("es")},
                                    {QStringLiteral("format"), QStringLiteral("vtt")},
                                    {QStringLiteral("vtt"), QStringLiteral("1.vtt")}},
                        QJsonObject{{QStringLiteral("index"), 2},
                                    {QStringLiteral("language"), QStringLiteral("fr")},
                                    {QStringLiteral("format"), QStringLiteral("ass")},
                                    {QStringLiteral("vtt"), QStringLiteral("2.vtt")}}}}});
        QCOMPARE(marquee.size(), 3);
        QCOMPARE(marquee.at(0).file, QStringLiteral("0.srt"));
        QCOMPARE(marquee.at(1).file, QStringLiteral("1.vtt"));
        QCOMPARE(marquee.at(2).file, QStringLiteral("2.vtt"));

        const QVector<remote::Subtitle> tape = remote::parseSubtitles(QJsonObject{
            {QStringLiteral("subtitles"),
             QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("en-1")},
                                    {QStringLiteral("label"), QStringLiteral("English")},
                                    {QStringLiteral("format"), QStringLiteral("srt")}},
                        QJsonObject{{QStringLiteral("id"), QStringLiteral("de-2")},
                                    {QStringLiteral("label"), QStringLiteral("Deutsch")},
                                    {QStringLiteral("format"), QStringLiteral("vtt")}}}}});
        QCOMPARE(tape.size(), 2);
        QCOMPARE(tape.at(0).file, QStringLiteral("en-1.srt"));
        QCOMPARE(tape.at(1).file, QStringLiteral("de-2.vtt"));
    }

    void normalizesAddresses()
    {
        QString error;
        QCOMPARE(remote::normalizeBaseUrl(QStringLiteral("media.example.com:8420"), &error),
                 QUrl(QStringLiteral("http://media.example.com:8420")));
        QCOMPARE(remote::normalizeBaseUrl(QStringLiteral("https://media.example.com/api/v1/")),
                 QUrl(QStringLiteral("https://media.example.com")));
        QCOMPARE(remote::normalizeBaseUrl(QStringLiteral("https://media.example.com/marquee/")),
                 QUrl(QStringLiteral("https://media.example.com/marquee")));
        QVERIFY(!remote::normalizeBaseUrl(QStringLiteral("ftp://media.example.com"), &error).isValid());
        QVERIFY(!error.isEmpty());
        QVERIFY(!remote::normalizeBaseUrl(QStringLiteral("https://alex:secret@media.example.com")).isValid());
        QVERIFY(!remote::normalizeBaseUrl(QString()).isValid());
        QCOMPARE(remote::apiUrl(QUrl(QStringLiteral("https://media.example.com/marquee")),
                                QStringLiteral("catalog?cursor=4")),
                 QUrl(QStringLiteral("https://media.example.com/marquee/api/v1/catalog?cursor=4")));
    }

    // A full catalog lands in SQLite: titles, metadata, the server's
    // maturity, cached artwork and story maps; nothing names a path or the
    // token.
    void syncsCatalogArtworkAndStories()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject story = api.movie(QStringLiteral("m-story"), QStringLiteral("Branching"), 2018);
        story.insert(QStringLiteral("story"), true);
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Night Train"), 1999),
                                api.episode(QStringLiteral("e-1"), QStringLiteral("Harbor"), 1, 2,
                                            QStringLiteral("Fog")),
                                story};
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(result.value(QStringLiteral("reachable")).toBool());
        QCOMPARE(result.value(QStringLiteral("kind")).toString(), QStringLiteral("marquee-server"));

        const std::optional<MediaItem> movie = item(QStringLiteral("m-1"));
        QVERIFY(movie);
        QCOMPARE(movie->title, QStringLiteral("Night Train"));
        QCOMPARE(movie->year, 1999);
        QVERIFY(movie->isRemote());
        QVERIFY(movie->absolutePath.isEmpty());
        QCOMPARE(movie->remoteMaturity, 3);
        QCOMPARE(movie->durationSeconds, 5400);
        QVERIFY(movie->metadata);
        QCOMPARE(movie->metadata->overview, QStringLiteral("A film for the tests."));
        QVERIFY(QFileInfo(movie->posterAbsolutePath).isFile());
        QVERIFY(movie->posterAbsolutePath.startsWith(m_artwork));
        QVERIFY(QFileInfo(movie->backdropAbsolutePath).isFile());

        const std::optional<MediaItem> episode = item(QStringLiteral("e-1"));
        QVERIFY(episode);
        QVERIFY(episode->isEpisode());
        QCOMPARE(episode->showName, QStringLiteral("Harbor"));
        QCOMPARE(episode->seasonNumber, 1);
        QCOMPARE(episode->episodeNumber, 2);
        QVERIFY(QFileInfo(episode->showPosterAbsolutePath).isFile());
        QVERIFY(QFileInfo(episode->episodeStillAbsolutePath).isFile());

        QVERIFY(QFileInfo::exists(RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-story"))));
        // Once, though both the page and the catalog list the film.
        QCOMPARE(api.requests(QStringLiteral("/api/v1/story/m-story")).size(), 1);
        QVERIFY(item(QStringLiteral("m-story"))->remoteStory);

        // Every request carried the token in its header, none in its URL.
        for (const MockMediaApi::Logged &request : std::as_const(api.log)) {
            QCOMPARE(request.authorization, "Bearer " + api.token);
            QVERIFY(!request.query.contains(QString::fromUtf8(api.token)));
        }
        // The catalog file holds no token and no server address.
        m_store.reset();
        const QByteArray catalog = fileBytes(AppPaths::catalogFile())
            + fileBytes(AppPaths::catalogFile() + QStringLiteral("-wal"));
        QVERIFY(!catalog.contains(api.token));
        QVERIFY(!catalog.contains(QByteArrayLiteral("127.0.0.1")));
    }

    // The second sync asks for what changed since the first; a title the
    // server dropped goes, the rest keep their progress.
    void deltaSyncRemovesOnlyWhatLeft()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Two"), 2002)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        m_store->recordWatchProgress(m_profileId, remoteMediaId(kServer, QStringLiteral("m-1")),
                                     600'000, 5'400'000, false);

        api.cursor = 2;
        api.titles = QJsonArray{};
        api.removed = QStringList{QStringLiteral("m-2")};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/catalog")).constLast().query,
                 QStringLiteral("cursor=1"));
        QVERIFY(item(QStringLiteral("m-1")));
        QVERIFY(!item(QStringLiteral("m-2")));
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 600'000);
    }

    // An unreachable server, a dead tunnel, a server that cannot read its
    // own library: no row and no progress is lost.
    void unreachableServerKeepsEverything()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QString mediaId = remoteMediaId(kServer, QStringLiteral("m-1"));
        m_store->recordWatchProgress(m_profileId, mediaId, 900'000, 5'400'000, false);

        RemoteEndpoint gone = endpoint(api);
        api.stop();
        const QVariantMap refused = syncOnce(gone);
        QVERIFY(!refused.isEmpty());
        QVERIFY(!refused.value(QStringLiteral("reachable")).toBool());
        QVERIFY(item(QStringLiteral("m-1")));
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 900'000);

        SilentServer silent;
        QVERIFY(silent.start());
        gone.baseUrl = QUrl(silent.baseUrl());
        QElapsedTimer clock;
        clock.start();
        const QVariantMap timedOut = syncOnce(gone);
        QVERIFY(!timedOut.value(QStringLiteral("reachable")).toBool());
        QVERIFY2(clock.elapsed() < 10'000, "a dead tunnel costs the timeout, not more");
        QVERIFY(item(QStringLiteral("m-1")));

        // The server answers but cannot read its library: an empty full
        // answer removes nothing.
        MockMediaApi blind;
        QVERIFY(blind.start());
        blind.libraryAvailable = false;
        blind.titles = QJsonArray{};
        QVERIFY(syncOnce(endpoint(blind)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(item(QStringLiteral("m-1")));
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 900'000);
    }

    // A catalog answer that does not arrive whole, or is not a catalog,
    // changes no row: the server's titles and their progress stay, and the
    // sync ends as failed, not as connected.
    void aCatalogThatDoesNotArriveWholeChangesNothing_data()
    {
        QTest::addColumn<QString>("fault");
        QTest::addColumn<bool>("everyRoute");
        QTest::newRow("cut") << QStringLiteral("cut") << false;
        QTest::newRow("cut at once") << QStringLiteral("cut at once") << false;
        QTest::newRow("stalled") << QStringLiteral("stalled") << false;
        QTest::newRow("html page") << QStringLiteral("html") << false;
        QTest::newRow("status ok") << QStringLiteral("status") << false;
        QTest::newRow("empty body") << QStringLiteral("empty") << false;
        QTest::newRow("every route status ok") << QStringLiteral("status") << true;
        QTest::newRow("every route html page") << QStringLiteral("html") << true;
    }

    void aCatalogThatDoesNotArriveWholeChangesNothing()
    {
        QFETCH(QString, fault);
        QFETCH(bool, everyRoute);
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Two"), 2002)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QString one = remoteMediaId(kServer, QStringLiteral("m-1"));
        m_store->recordWatchProgress(m_profileId, one, 900'000, 5'400'000, false);
        QCOMPARE(projection().size(), 2);

        // The first bytes of the real answer.
        const QByteArray whole = QJsonDocument(QJsonObject{{QStringLiteral("cursor"), QStringLiteral("2")},
                                                           {QStringLiteral("full"), true},
                                                           {QStringLiteral("titles"), api.titles}})
                                     .toJson(QJsonDocument::Compact);
        const QByteArray start = whole.left(100);
        api.intercept = [&](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (!everyRoute && request.path != QLatin1String("/api/v1/catalog")) {
                return std::nullopt;
            }
            if (fault == QLatin1String("cut")) {
                // 50000 bytes promised, 100 sent, and the connection closes
                // once the client has read the headers.
                QTimer::singleShot(300, [&api] { api.stop(); });
                server::HttpResponse response = server::HttpResponse::json(200, start);
                response.setHeader("Content-Length", "50000");
                return response;
            }
            if (fault == QLatin1String("cut at once")) {
                // 50000 bytes promised, 100 sent, then the connection closes.
                auto buffer = std::make_shared<QBuffer>();
                buffer->setData(start);
                buffer->open(QIODevice::ReadOnly);
                server::HttpResponse response;
                response.status = 200;
                response.setHeader("Content-Type", "application/json");
                response.file = buffer;
                response.length = 50'000;
                return response;
            }
            if (fault == QLatin1String("stalled")) {
                // 50000 bytes promised, 100 sent, then nothing.
                server::HttpResponse response = server::HttpResponse::json(200, start);
                response.setHeader("Content-Length", "50000");
                return response;
            }
            if (fault == QLatin1String("html")) {
                return server::HttpResponse::bytes(
                    200, "<!doctype html><title>Sign in</title><p>Sign in to continue.</p>",
                    "text/html");
            }
            if (fault == QLatin1String("status")) {
                return server::HttpResponse::json(200, R"({"status":"ok"})");
            }
            return server::HttpResponse::bytes(200, QByteArray(), "application/json");
        };

        m_sync->setTimeoutsForTest(500, 50);
        const quint16 port = api.port();
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(!result.isEmpty());
        QVERIFY2(!result.value(QStringLiteral("reachable")).toBool(),
                 qPrintable(result.value(QStringLiteral("message")).toString()));
        QCOMPARE(result.value(QStringLiteral("status")).toInt(), 0);
        QVERIFY(!result.value(QStringLiteral("message")).toString().isEmpty());
        // Something answered whole, but not as a media server: Settings says
        // so, as a test does, not that the network is down.
        const bool answeredWhole = fault == QLatin1String("html") || fault == QLatin1String("status")
                           || fault == QLatin1String("empty");
        QCOMPARE(result.value(QStringLiteral("notAMediaServer")).toBool(), answeredWhole);
        QCOMPARE(projection().size(), 2);
        QVERIFY(item(QStringLiteral("m-2")));
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 900'000);

        // Whole again, it syncs as before.
        api.intercept = nullptr;
        if (fault == QLatin1String("cut")) {
            QVERIFY(api.start(port));
        }
        m_sync->setTimeoutsForTest(2'000, 50);
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(projection().size(), 2);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 900'000);
    }

    void refusedTokenReportsUnpaired()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        RemoteEndpoint wrong = endpoint(api);
        wrong.token = "mq_not_the_token";
        const QVariantMap result = syncOnce(wrong);
        QVERIFY(result.value(QStringLiteral("reachable")).toBool());
        QCOMPARE(result.value(QStringLiteral("status")).toInt(), 401);
    }

    // Watch state moves both ways and merges by `updated_at`: the server's
    // newer row wins here, this machine's newer row reaches the server, and a
    // second sync changes nothing.
    void watchStateSyncsBothWays()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Two"), 2002)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());

        const QString one = remoteMediaId(kServer, QStringLiteral("m-1"));
        const QString two = remoteMediaId(kServer, QStringLiteral("m-2"));
        // Older here than on the server.
        QVERIFY(m_store->mergeWatchProgress(
            m_profileId, CatalogStore::WatchProgressRow{
                             .mediaId = one, .positionMs = 200'000, .durationMs = 5'400'000,
                             .completed = false,
                             .updatedAt = QDateTime::fromString(QStringLiteral("2026-12-01T10:00:00.000Z"),
                                                                Qt::ISODateWithMs)}));
        api.watch[QStringLiteral("srv-main")].insert(
            QStringLiteral("m-1"),
            QJsonObject{{QStringLiteral("id"), QStringLiteral("m-1")},
                        {QStringLiteral("position_ms"), 3'000'000},
                        {QStringLiteral("duration_ms"), 5'400'000},
                        {QStringLiteral("watched"), false},
                        {QStringLiteral("updated_at"), QStringLiteral("2026-12-02T10:00:00.000Z")}});
        // Only here.
        m_store->recordWatchProgress(m_profileId, two, 1'200'000, 5'400'000, false);

        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 3'000'000);
        const QJsonObject pushed = api.watch[QStringLiteral("srv-main")].value(QStringLiteral("m-2"));
        QCOMPARE(pushed.value(QStringLiteral("position_ms")).toInteger(), 1'200'000);
        QCOMPARE(pushed.value(QStringLiteral("id")).toString(), QStringLiteral("m-2"));
        // The profile header names the server's profile.
        const QList<MockMediaApi::Logged> puts =
            api.requests(QStringLiteral("/api/v1/profiles/srv-main/watch-state"));
        QVERIFY(!puts.isEmpty());
        QCOMPARE(puts.constLast().profile, QByteArray("srv-main"));

        // A recording made later reaches the server by itself.
        m_store->recordWatchProgress(m_profileId, two, 1'500'000, 5'400'000, false);
        m_sync->schedulePush(kServer);
        QTRY_COMPARE_WITH_TIMEOUT(api.watch[QStringLiteral("srv-main")]
                                      .value(QStringLiteral("m-2"))
                                      .value(QStringLiteral("position_ms"))
                                      .toInteger(),
                                  1'500'000, 10'000);

        // Idempotent: the same states again apply nothing.
        const qsizetype before = api.watch[QStringLiteral("srv-main")].size();
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.watch[QStringLiteral("srv-main")].size(), before);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 3'000'000);
    }

    // A title on a drive the server cannot read is stored as such and comes
    // back when a delta says the drive is back; a title the catalog says
    // nothing about (Tape Machine names no such field) is available.
    void aTitleOnAnOfflineDriveIsKeptUnavailable()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject away = api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001);
        away.insert(QStringLiteral("available"), false);
        api.titles = QJsonArray{away, api.movie(QStringLiteral("m-2"), QStringLiteral("Two"), 2002)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(item(QStringLiteral("m-1")).has_value());
        QVERIFY(!item(QStringLiteral("m-1"))->remoteAvailable);
        QVERIFY(item(QStringLiteral("m-2"))->remoteAvailable);

        away.insert(QStringLiteral("available"), true);
        api.titles.replace(0, away);
        ++api.cursor;
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(item(QStringLiteral("m-1"))->remoteAvailable);
    }

    // Tape Machine says whether it can read its library once per catalog
    // page, not per title: while it cannot, none of its titles plays, and
    // the first page that says it can again brings them all back.
    void aTapeMachineThatCannotReadItsLibraryPlaysNothing()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-t"), QStringLiteral("Tape Film"), 1990)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(item(QStringLiteral("m-t"))->remoteAvailable);

        // No title changed, so its deltas list none: the flag alone says the
        // library went, and that changes what the library shows.
        api.deltaTitles = QJsonArray{};
        QSignalSpy changed(m_sync.get(), &RemoteSync::catalogChanged);
        api.libraryAvailable = false;
        ++api.cursor;
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/catalog")).constLast().query,
                 QStringLiteral("cursor=%1").arg(api.cursor - 1));
        QCOMPARE(changed.size(), 1);
        QVERIFY(item(QStringLiteral("m-t")).has_value());
        QVERIFY(!item(QStringLiteral("m-t"))->remoteAvailable);

        // Nothing changed at all: nothing to show again.
        ++api.cursor;
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(changed.size(), 1);

        api.libraryAvailable = true;
        ++api.cursor;
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(changed.size(), 2);
        QVERIFY(item(QStringLiteral("m-t"))->remoteAvailable);
    }

    // The server refuses an offline title's own artwork until its drive is
    // back, so the art of titles it can read comes first and the refusals
    // cannot use up each sync's share before them.
    void artworkOfTitlesTheServerCanReadComesFirst()
    {
        RemoteTitle away;
        away.remoteId = QStringLiteral("m-a");
        away.kind = QStringLiteral("movie");
        away.title = QStringLiteral("Away");
        away.available = false;
        away.hasPoster = true;
        RemoteTitle here = away;
        here.remoteId = QStringLiteral("m-b");
        here.title = QStringLiteral("Here");
        here.available = true;
        QVERIFY(m_store->applyRemoteCatalog(kServer, RemoteCatalogPage{.cursor = QStringLiteral("1"),
                                                                       .titles = {away, here},
                                                                       .removed = {}}));
        const QVector<RemoteArtworkNeed> first = m_store->remoteArtworkNeeds(kServer, 1);
        QCOMPARE(first.size(), 1);
        QCOMPARE(first.first().remoteId, QStringLiteral("m-b"));
        QCOMPARE(m_store->remoteArtworkNeeds(kServer, 10).size(), 2);
    }

    // A new token may show other titles and match the profiles to other ones
    // there: before the first sync under it asks for the catalog, the
    // server's cursor and the clears that covered it go, and its titles and
    // their progress here stay. Syncs under the same token start nothing over.
    void aNewTokenStartsTheServerOver()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QString one = remoteMediaId(kServer, QStringLiteral("m-1"));
        m_store->recordWatchProgress(m_profileId, one, 1'200'000, 5'400'000, false);
        m_store->clearWatchHistory(m_profileId, {{kServer, api.token}});
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        const QString cursor = m_store->remoteCursor(kServer);
        QVERIFY(!cursor.isEmpty());
        api.log.clear();
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/catalog")).constFirst().query,
                 QStringLiteral("cursor=") + cursor);
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        // The catalog fails, so what the start-over kept shows before anything
        // arrives again.
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        api.intercept = [](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/catalog")) {
                return server::HttpResponse::json(
                    500, QByteArrayLiteral(R"({"error":"internal","message":"down"})"));
            }
            return std::nullopt;
        };
        api.log.clear();
        QCOMPARE(syncOnce(endpoint(api)).value(QStringLiteral("status")).toInt(), 500);
        const QList<MockMediaApi::Logged> catalogs = api.requests(QStringLiteral("/api/v1/catalog"));
        QCOMPARE(catalogs.size(), 1);
        QVERIFY(catalogs.first().query.isEmpty());
        QVERIFY(m_store->remoteCursor(kServer).isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 0);
        QVERIFY(item(QStringLiteral("m-1")).has_value());
        QCOMPARE(m_store->watchProgress(m_profileId).size(), 1);
    }

    // When the catalog cannot record a new token, the sync stops once the
    // server has answered its capabilities: no catalog or watch state is read
    // and nothing is sent, and the server's cursor and the clears that
    // covered it stay. The first sync after a restart is refused the same
    // way, and the next one that can record the token starts the server over.
    void aNewTokenTheCatalogCannotRecordIsTriedAgain()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QString cursor = m_store->remoteCursor(kServer);
        m_store->recordWatchProgress(m_profileId, remoteMediaId(kServer, QStringLiteral("m-1")),
                                     1'200'000, 5'400'000, false);
        m_store->clearWatchHistory(m_profileId, {{kServer, api.token}});
        QVERIFY(execute(AppPaths::catalogFile(),
                        QStringLiteral("CREATE TRIGGER refuse_token BEFORE UPDATE OF "
                                       "token_fingerprint ON remote_sync BEGIN "
                                       "SELECT RAISE(ABORT, 'refused for the test'); END")));

        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        const auto refused = [this, &api] {
            api.log.clear();
            const QVariantMap result = syncOnce(endpoint(api));
            return result.value(QStringLiteral("message")).toString()
                    == QStringLiteral("The server's catalog could not be stored.")
                && api.log.size() == 1
                && api.log.constFirst().path == QStringLiteral("/api/v1/capabilities");
        };
        QVERIFY(refused());
        QCOMPARE(m_store->remoteCursor(kServer), cursor);
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);
        m_sync = std::make_unique<RemoteSync>([this]() -> CatalogStore & { return *m_store; },
                                              m_artwork);
        m_sync->setTimeoutsForTest(2'000, 50);
        QVERIFY(refused());
        QCOMPARE(m_store->remoteCursor(kServer), cursor);
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        QVERIFY(execute(AppPaths::catalogFile(), QStringLiteral("DROP TRIGGER refuse_token")));
        api.log.clear();
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QList<MockMediaApi::Logged> catalogs = api.requests(QStringLiteral("/api/v1/catalog"));
        QCOMPARE(catalogs.size(), 1);
        QVERIFY(catalogs.first().query.isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 0);
    }

    // A server paired again, while switched off say, is paired under its new
    // token at a clear made before its next sync: the clear starts it over
    // first and covers it after, so that sync stores and sends the server's
    // progress from before the clear as the clear.
    void aServerPairedAgainBeforeAClearIsClearedUnderItsNewToken()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        api.watch[QStringLiteral("srv-main")].insert(QStringLiteral("m-1"), anHourAgo(1'200'000));
        m_store->clearWatchHistory(m_profileId, {{kServer, api.token}});
        QVERIFY(m_store->remoteCursor(kServer).isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 0);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 0);
    }

    // A server added but not yet paired when the history is cleared was out
    // of the clear's reach: its first sync keeps the history it has there.
    void aServerFirstPairedAfterAClearKeepsItsHistory()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        api.watch[QStringLiteral("srv-main")].insert(QStringLiteral("m-1"), anHourAgo(1'200'000));
        m_store->clearWatchHistory(m_profileId);
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 0);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 1'200'000);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 1'200'000);
    }

    // A server paired before the clear is in its reach even when no sync got
    // past its first request by then, since the clear records its token:
    // once it answers, its progress from before the clear is stored as the
    // clear and sent back.
    void aServerPairedButNotYetReachedAtAClearIsCleared()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        api.watch[QStringLiteral("srv-main")].insert(QStringLiteral("m-1"), anHourAgo(1'200'000));
        api.intercept = [](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/capabilities")) {
                return server::HttpResponse::json(
                    503, QByteArrayLiteral(R"({"error":"starting","message":"starting"})"));
            }
            return std::nullopt;
        };
        QCOMPARE(syncOnce(endpoint(api)).value(QStringLiteral("status")).toInt(), 503);
        api.intercept = {};
        m_store->clearWatchHistory(m_profileId, {{kServer, api.token}});

        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 0);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 0);
    }

    // The profiles matched under one token are not used under another: a
    // push after a token change waits for a sync that matches them again,
    // and that sync sends what the push held.
    void aPushAfterANewTokenWaitsForItsProfiles()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        api.intercept = [](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/catalog")) {
                return server::HttpResponse::json(
                    500, QByteArrayLiteral(R"({"error":"internal","message":"down"})"));
            }
            return std::nullopt;
        };
        QCOMPARE(syncOnce(endpoint(api)).value(QStringLiteral("status")).toInt(), 500);

        api.log.clear();
        m_store->recordWatchProgress(m_profileId, remoteMediaId(kServer, QStringLiteral("m-1")),
                                     1'200'000, 5'400'000, false);
        m_sync->schedulePush(kServer);
        QTest::qWait(300);
        QVERIFY(api.requests(QStringLiteral("/api/v1/profiles/srv-main/watch-state")).isEmpty());

        api.intercept = {};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.watch[QStringLiteral("srv-main")]
                     .value(QStringLiteral("m-1"))
                     .value(QStringLiteral("position_ms"))
                     .toInteger(),
                 1'200'000);
    }

    // A server left out of a sync request, switched off say, has its sync
    // stopped and the one waiting behind it dropped: nothing under the token
    // it had runs again. Paired again while off and covered by a clear under
    // the new token, it keeps that clear and gets it when it is synced.
    void aServerLeftOutOfASyncStopsWhatRunsUnderItsToken()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QVector<LocalProfileRef> profiles{
            LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}};

        // One sync waits on its catalog, and another waits behind it.
        api.hold = [](const server::HttpRequest &request) {
            return request.path == QLatin1String("/api/v1/catalog");
        };
        m_sync->syncServers({endpoint(api)}, profiles);
        m_sync->syncServers({endpoint(api)}, profiles);
        QTRY_COMPARE(api.heldCount(), 1);

        // Switched off, then paired again: the server still accepts the first
        // token, and holds progress from before the clear.
        QSignalSpy finished(m_sync.get(), &RemoteSync::syncFinished);
        m_sync->syncServers({}, profiles);
        const QByteArray first = api.token;
        api.formerTokens = {first};
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        api.watch[QStringLiteral("srv-main")].insert(QStringLiteral("m-1"), anHourAgo(1'200'000));
        m_store->clearWatchHistory(m_profileId, {{kServer, api.token}});
        api.hold = {};
        api.log.clear();
        api.answerHeld();
        QTest::qWait(500);
        // The held catalog is answered, and nothing follows it.
        QCOMPARE(api.log.size(), 1);
        QCOMPARE(finished.count(), 0);
        QVERIFY(m_store->remoteCursor(kServer).isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        // Switched on: the whole catalog under the new token, and the clear.
        api.log.clear();
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(api.requests(QStringLiteral("/api/v1/catalog")).constFirst().query.isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 0);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 0);
        // Nothing under the first token follows, not the sync that waited
        // behind the stopped one either.
        QTest::qWait(500);
        QVERIFY(std::none_of(api.log.cbegin(), api.log.cend(),
                             [&first](const MockMediaApi::Logged &request) {
                                 return request.authorization == "Bearer " + first;
                             }));
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);
    }

    // A story map that does not come waits until a catalog page lists its
    // title again, after a restart too, and a sync stopped after that page
    // leaves it to the next. A missing map does not hold back the maps after
    // it. After a network error from a server still there, the sync leaves
    // them to the next one and goes on.
    void aStoryMapThatDidNotComeWaitsUntilItsTitleIsListedAgain()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonArray stories;
        for (const QString &remoteId : {QStringLiteral("m-a"), QStringLiteral("m-b"),
                                        QStringLiteral("m-c")}) {
            QJsonObject story = api.movie(remoteId, QStringLiteral("Branching"), 2018);
            story.insert(QStringLiteral("story"), true);
            stories.push_back(story);
        }
        QJsonArray titles = stories;
        titles.push_back(api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001));
        api.titles = titles;
        api.watch[QStringLiteral("srv-main")].insert(QStringLiteral("m-1"), anHourAgo(1'200'000));
        bool broken = true;
        api.intercept = [&broken](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (broken && request.path == QLatin1String("/api/v1/story/m-a")) {
                return server::HttpResponse::error(404, QStringLiteral("not_found"),
                                                   QStringLiteral("No story map."));
            }
            if (broken && request.path == QLatin1String("/api/v1/story/m-b")) {
                return server::HttpResponse::bytes(200, QByteArray(5 * 1024 * 1024, ' '),
                                                   "application/json");
            }
            return std::nullopt;
        };
        const auto map = [this](const QString &remoteId) {
            return QFileInfo::exists(RemoteSync::storyMapPath(m_artwork, kServer, remoteId));
        };
        const auto asked = [&api](const QString &remoteId) {
            return api.requests(QStringLiteral("/api/v1/story/") + remoteId).size();
        };
        // Each sync after the first gets a delta that lists `listed`.
        const auto syncDelta = [this, &api](const QJsonArray &listed) {
            ++api.cursor;
            api.deltaTitles = listed;
            const QVariantMap result = syncOnce(endpoint(api));
            const QList<MockMediaApi::Logged> catalogs = api.requests(QStringLiteral("/api/v1/catalog"));
            return !catalogs.isEmpty()
                && catalogs.constLast().query == QStringLiteral("cursor=%1").arg(api.cursor - 1)
                && result.value(QStringLiteral("reachable")).toBool();
        };

        // m-a is missing, and the sync goes on to m-b. m-b is too large, and
        // the server's capabilities still come: the sync leaves m-c to the
        // next one and goes on with watch state.
        const QVariantMap first = syncOnce(endpoint(api));
        QVERIFY(first.value(QStringLiteral("reachable")).toBool());
        QCOMPARE(asked(QStringLiteral("m-a")), 1);
        QCOMPARE(asked(QStringLiteral("m-b")), 1);
        QCOMPARE(asked(QStringLiteral("m-c")), 0);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 1'200'000);

        // The next sync gets m-c, though its delta lists nothing. m-a and m-b
        // are not asked for again, after a restart either.
        api.log.clear();
        QVERIFY(syncDelta(QJsonArray{}));
        QVERIFY(map(QStringLiteral("m-c")));
        m_sync = std::make_unique<RemoteSync>([this]() -> CatalogStore & { return *m_store; },
                                              m_artwork);
        m_sync->setTimeoutsForTest(2'000, 50);
        QVERIFY(syncDelta(QJsonArray{}));
        QCOMPARE(asked(QStringLiteral("m-a")), 0);
        QCOMPARE(asked(QStringLiteral("m-b")), 0);
        QCOMPARE(asked(QStringLiteral("m-c")), 1);

        // The server sends them now and lists m-a and m-b as changed, but
        // that sync stops before their maps come: the next one gets them,
        // though its delta lists nothing.
        broken = false;
        api.hold = [](const server::HttpRequest &request) {
            return request.path.startsWith(QLatin1String("/api/v1/story/"));
        };
        ++api.cursor;
        api.deltaTitles = QJsonArray{stories.at(0), stories.at(1)};
        const QVector<LocalProfileRef> profiles{
            LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}};
        m_sync->syncServers({endpoint(api)}, profiles);
        QTRY_COMPARE(api.heldCount(), 1);
        m_sync->syncServers({}, profiles);
        api.hold = {};
        api.answerHeld();
        QTest::qWait(300);
        QVERIFY(!map(QStringLiteral("m-a")));
        QVERIFY(syncDelta(QJsonArray{}));
        QVERIFY(map(QStringLiteral("m-a")));
        QVERIFY(map(QStringLiteral("m-b")));
    }

    // A story map that got no answer because its server went away is asked
    // for again: the server's capabilities do not come either, so the sync
    // ends as unreachable and marks nothing.
    void aStoryMapAServerThatWentAwayDidNotSendIsAskedForAgain()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject story = api.movie(QStringLiteral("m-story"), QStringLiteral("Branching"), 2018);
        story.insert(QStringLiteral("story"), true);
        api.titles = QJsonArray{story};
        // The server answers its catalog, and then nothing.
        bool gone = false;
        QStringList held;
        api.intercept = [&gone](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/catalog")) {
                gone = true;
            }
            return std::nullopt;
        };
        api.hold = [&gone, &held](const server::HttpRequest &request) {
            if (gone) {
                held.push_back(request.path);
            }
            return gone;
        };
        m_sync->setTimeoutsForTest(1'000, 50);
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(!result.isEmpty());
        QVERIFY(!result.value(QStringLiteral("reachable")).toBool());
        QCOMPARE(held, (QStringList{QStringLiteral("/api/v1/story/m-story"),
                                    QStringLiteral("/api/v1/capabilities")}));
        const QString map = RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-story"));
        QVERIFY(!QFileInfo::exists(map));

        // It is back, and its delta lists nothing.
        gone = false;
        api.hold = {};
        api.intercept = {};
        api.answerHeld();
        m_sync->setTimeoutsForTest(2'000, 50);
        ++api.cursor;
        api.deltaTitles = QJsonArray{};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/catalog")).constLast().query,
                 QStringLiteral("cursor=1"));
        QVERIFY(QFileInfo::exists(map));
    }

    // After a network error on a story map, an answer to the capabilities
    // that is not them (a tunnel's error or sign-in page, a redirect, a
    // refused token) ends the sync as it would at its start, and marks
    // nothing; the catalog does not record the server as there.
    void aStoryMapCheckAnsweredWithoutCapabilitiesEndsTheSync_data()
    {
        QTest::addColumn<QString>("answer");
        QTest::addColumn<bool>("reachable");
        QTest::addColumn<int>("status");
        QTest::newRow("proxy error") << QStringLiteral("502") << true << 502;
        QTest::newRow("sign-in page") << QStringLiteral("html") << false << 0;
        QTest::newRow("redirect") << QStringLiteral("302") << true << 302;
        QTest::newRow("token refused") << QStringLiteral("401") << true << 401;
    }

    void aStoryMapCheckAnsweredWithoutCapabilitiesEndsTheSync()
    {
        QFETCH(QString, answer);
        QFETCH(bool, reachable);
        QFETCH(int, status);
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject story = api.movie(QStringLiteral("m-story"), QStringLiteral("Branching"), 2018);
        story.insert(QStringLiteral("story"), true);
        api.titles = QJsonArray{story};
        // The map comes too large, and then something else answers for the
        // server.
        bool gone = false;
        api.intercept = [&gone, &answer](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/catalog")) {
                gone = true;
            } else if (request.path == QLatin1String("/api/v1/story/m-story")) {
                return server::HttpResponse::bytes(200, QByteArray(5 * 1024 * 1024, ' '),
                                                   "application/json");
            } else if (gone && request.path == QLatin1String("/api/v1/capabilities")) {
                if (answer == QLatin1String("html")) {
                    return server::HttpResponse::bytes(
                        200, "<!doctype html><title>Sign in</title><p>Sign in to continue.</p>",
                        "text/html");
                }
                if (answer == QLatin1String("302")) {
                    server::HttpResponse response = server::HttpResponse::bytes(302, QByteArray(), "text/html");
                    response.setHeader("Location", "/sign-in");
                    return response;
                }
                return server::HttpResponse::error(answer.toInt(), QStringLiteral("gone"),
                                                   QStringLiteral("Not the server."));
            }
            return std::nullopt;
        };
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(!result.isEmpty());
        QCOMPARE(result.value(QStringLiteral("reachable")).toBool(), reachable);
        QCOMPARE(result.value(QStringLiteral("status")).toInt(), status);
        QCOMPARE(rootAvailable(), 0);
        QCOMPARE(api.requests(QStringLiteral("/api/v1/capabilities")).size(), 2);
        QVERIFY(api.requests(QStringLiteral("/api/v1/profiles")).isEmpty());
        for (const MockMediaApi::Logged &entry : std::as_const(api.log)) {
            QVERIFY2(!entry.path.startsWith(QLatin1String("/api/v1/artwork/")), qPrintable(entry.path));
        }
        const QString map = RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-story"));
        QVERIFY(!QFileInfo::exists(map));

        // The server answers again, and its delta lists nothing.
        api.intercept = {};
        ++api.cursor;
        api.deltaTitles = QJsonArray{};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(rootAvailable(), 1);
        QVERIFY(QFileInfo::exists(map));
    }

    // A redirect at a sync's start is not the server's answer: the sync
    // follows none, reads nothing past it, and the catalog does not record
    // the server as there. A push between syncs does not record it either,
    // whether the server takes it or refuses it, and progress a push could
    // not deliver goes with the next one.
    void aRedirectIsNotTheServersAnswer()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(rootAvailable(), 1);

        bool redirectPushes = false;
        api.intercept = [&redirectPushes](const server::HttpRequest &request)
            -> std::optional<server::HttpResponse> {
            const bool push = request.method == "PUT"
                && request.path == QLatin1String("/api/v1/profiles/srv-main/watch-state");
            if (request.path != QLatin1String("/api/v1/capabilities") && !(push && redirectPushes)) {
                return std::nullopt;
            }
            server::HttpResponse response = server::HttpResponse::bytes(302, QByteArray(), "text/html");
            response.setHeader("Location", "/sign-in");
            return response;
        };
        api.log.clear();
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(!result.isEmpty());
        QCOMPARE(result.value(QStringLiteral("status")).toInt(), 302);
        QCOMPARE(result.value(QStringLiteral("message")).toString(),
                 QStringLiteral("The address redirects elsewhere (302), and Marquee does not follow it. "
                                "Check the server's address, and any sign-in in front of it."));
        QCOMPARE(rootAvailable(), 0);
        QVERIFY(api.requests(QStringLiteral("/api/v1/catalog")).isEmpty());

        // A push the server takes asks nothing that says it is there.
        const QString mediaId = remoteMediaId(kServer, QStringLiteral("m-1"));
        const QString pushPath = QStringLiteral("/api/v1/profiles/srv-main/watch-state");
        m_store->recordWatchProgress(m_profileId, mediaId, 1'200'000, 5'400'000, false);
        m_sync->schedulePush(kServer);
        QTRY_COMPARE(api.requests(pushPath).size(), 1);
        QCOMPARE(rootAvailableOnceThePushEnds(api), 0);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 1'200'000);

        // Nor does one it refuses, which leaves the progress to the next.
        redirectPushes = true;
        m_store->recordWatchProgress(m_profileId, mediaId, 1'500'000, 5'400'000, false);
        m_sync->schedulePush(kServer);
        QTRY_COMPARE(api.requests(pushPath).size(), 2);
        QCOMPARE(rootAvailableOnceThePushEnds(api), 0);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 1'200'000);

        api.intercept = {};
        m_sync->schedulePush(kServer);
        QTRY_COMPARE(serverPosition(api, QStringLiteral("m-1")), 1'500'000);
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(rootAvailable(), 1);
    }

    // A sync stopped while it asks whether its server is still there, after a
    // network error on a story map, marks nothing and asks for nothing more.
    void aSyncStoppedDuringItsStoryMapCheckMarksNothing()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject story = api.movie(QStringLiteral("m-story"), QStringLiteral("Branching"), 2018);
        story.insert(QStringLiteral("story"), true);
        api.titles = QJsonArray{story};
        bool listed = false;
        api.intercept = [&listed](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/catalog")) {
                listed = true;
            } else if (request.path == QLatin1String("/api/v1/story/m-story")) {
                return server::HttpResponse::bytes(200, QByteArray(5 * 1024 * 1024, ' '),
                                                   "application/json");
            }
            return std::nullopt;
        };
        api.hold = [&listed](const server::HttpRequest &request) {
            return listed && request.path == QLatin1String("/api/v1/capabilities");
        };
        const QVector<LocalProfileRef> profiles{
            LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}};
        m_sync->syncServers({endpoint(api)}, profiles);
        QTRY_COMPARE(api.heldCount(), 1);
        m_sync->syncServers({}, profiles);
        api.hold = {};
        api.answerHeld();
        QTest::qWait(300);
        // The check was answered, and nothing followed it.
        QCOMPARE(api.requests(QStringLiteral("/api/v1/capabilities")).size(), 2);
        QVERIFY(api.requests(QStringLiteral("/api/v1/profiles")).isEmpty());
        for (const MockMediaApi::Logged &entry : std::as_const(api.log)) {
            QVERIFY2(!entry.path.startsWith(QLatin1String("/api/v1/artwork/")), qPrintable(entry.path));
        }

        // The next sync, whose delta lists nothing, gets the map.
        api.intercept = {};
        ++api.cursor;
        api.deltaTitles = QJsonArray{};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(QFileInfo::exists(RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-story"))));
    }

    // The maps of the titles a page lists come first. One that a stopped sync
    // left behind and the server cannot send leaves the maps after it to the
    // next sync, and the sync goes on.
    void aStoryMapLeftBehindDoesNotHoldBackThePagesOwn()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        const auto story = [&api](const QString &remoteId) {
            QJsonObject title = api.movie(remoteId, QStringLiteral("Branching"), 2018);
            title.insert(QStringLiteral("story"), true);
            return title;
        };
        api.titles = QJsonArray{story(QStringLiteral("m-big")), story(QStringLiteral("m-old"))};
        api.intercept = [](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path == QLatin1String("/api/v1/story/m-big")) {
                return server::HttpResponse::bytes(200, QByteArray(5 * 1024 * 1024, ' '),
                                                   "application/json");
            }
            return std::nullopt;
        };
        api.hold = [](const server::HttpRequest &request) {
            return request.path.startsWith(QLatin1String("/api/v1/story/"));
        };
        const QVector<LocalProfileRef> profiles{
            LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}};
        m_sync->syncServers({endpoint(api)}, profiles);
        QTRY_COMPARE(api.heldCount(), 1);
        m_sync->syncServers({}, profiles);
        api.hold = {};
        api.answerHeld();
        QTest::qWait(300);

        // The server adds an interactive film; its delta lists that alone.
        const QJsonObject added = story(QStringLiteral("m-new"));
        api.titles.push_back(added);
        ++api.cursor;
        api.deltaTitles = QJsonArray{added};
        api.log.clear();
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(!result.isEmpty());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/catalog")).constFirst().query,
                 QStringLiteral("cursor=1"));
        QVERIFY(QFileInfo::exists(RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-new"))));
        QCOMPARE(api.requests(QStringLiteral("/api/v1/story/m-big")).size(), 1);
        QCOMPARE(api.requests(QStringLiteral("/api/v1/story/m-old")).size(), 0);
        QVERIFY(result.value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/profiles")).size(), 1);

        // The next sync gets m-old and does not ask for m-big again.
        ++api.cursor;
        api.deltaTitles = QJsonArray{};
        api.log.clear();
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/story/m-big")).size(), 0);
        QVERIFY(QFileInfo::exists(RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-old"))));
    }

    // A story map that a stopped sync did not get, its server switched off
    // say, comes with the next sync, though the catalog lists the title as
    // changed no more.
    void aStoryMapAStoppedSyncLeftBehindComesWithTheNext()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject story = api.movie(QStringLiteral("m-story"), QStringLiteral("Branching"), 2018);
        story.insert(QStringLiteral("story"), true);
        api.titles = QJsonArray{story};
        api.hold = [](const server::HttpRequest &request) {
            return request.path.startsWith(QLatin1String("/api/v1/story/"));
        };
        const QVector<LocalProfileRef> profiles{
            LocalProfileRef{.id = m_profileId, .name = QStringLiteral("Main")}};
        m_sync->syncServers({endpoint(api)}, profiles);
        QTRY_COMPARE(api.heldCount(), 1);
        m_sync->syncServers({}, profiles);
        api.hold = {};
        api.answerHeld();
        QTest::qWait(300);
        const QString map = RemoteSync::storyMapPath(m_artwork, kServer, QStringLiteral("m-story"));
        QVERIFY(!QFileInfo::exists(map));

        // The server moved on, and its delta does not list the film.
        ++api.cursor;
        api.deltaTitles = QJsonArray{};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/catalog")).constLast().query,
                 QStringLiteral("cursor=1"));
        QVERIFY(item(QStringLiteral("m-story")).has_value());
        QVERIFY(QFileInfo::exists(map));
    }

    // State kept for no token, as a server synced before the catalog recorded
    // tokens has, starts over at the next sync: its cursor goes, and so does
    // a clear made while the server had no token, so it keeps its history.
    void stateKeptForNoTokenStartsOver()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(execute(AppPaths::catalogFile(),
                        QStringLiteral("UPDATE remote_sync SET token_fingerprint = NULL")));
        QVERIFY(!m_store->remoteCursor(kServer).isEmpty());
        api.watch[QStringLiteral("srv-main")].insert(QStringLiteral("m-1"), anHourAgo(1'200'000));
        // No token for the server then: its token file could not be read, say.
        m_store->clearWatchHistory(m_profileId);
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 1);

        api.log.clear();
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QVERIFY(api.requests(QStringLiteral("/api/v1/catalog")).constFirst().query.isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), clearRecords()), 0);
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, 1'200'000);
        QCOMPARE(serverPosition(api, QStringLiteral("m-1")), 1'200'000);
    }

    // Clearing keeps each row at zero, at the time of the clear, and a row
    // from before the clear that arrives later is stored as the clear, so a
    // sync sends it back to whoever still holds that progress. Progress after
    // the clear and other profiles are untouched, and deleting the profile's
    // progress forgets the clear with the rows.
    void aClearedHistoryTurnsOlderProgressIntoTheClear()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Two"), 2002),
                                api.movie(QStringLiteral("m-3"), QStringLiteral("Three"), 2003)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QString one = remoteMediaId(kServer, QStringLiteral("m-1"));
        const QString two = remoteMediaId(kServer, QStringLiteral("m-2"));
        const QString three = remoteMediaId(kServer, QStringLiteral("m-3"));
        const auto row = [](const QString &mediaId, qint64 positionMs, const QDateTime &at,
                            bool completed = false) {
            return CatalogStore::WatchProgressRow{.mediaId = mediaId, .positionMs = positionMs,
                                                  .durationMs = 5'400'000, .completed = completed,
                                                  .updatedAt = at};
        };
        // A minute old, so the clear's own time is the later one.
        const QDateTime watched = QDateTime::currentDateTimeUtc().addSecs(-60);
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(one, 1'200'000, watched)));
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(two, 0, watched, true)));
        QVERIFY(item(QStringLiteral("m-1"))->hasProgress());
        QVERIFY(item(QStringLiteral("m-2"))->watched);
        const QDateTime beforeClear = QDateTime::currentDateTimeUtc();

        m_store->clearWatchHistory(m_profileId);
        const QVector<CatalogStore::WatchProgressRow> rows = m_store->watchProgress(m_profileId);
        QCOMPARE(rows.size(), 2);
        const QDateTime clearedAt = rows.first().updatedAt;
        QVERIFY(clearedAt >= beforeClear.addMSecs(-1));
        for (const CatalogStore::WatchProgressRow &cleared : rows) {
            QCOMPARE(cleared.positionMs, qint64{0});
            QVERIFY(!cleared.completed);
            QCOMPARE(cleared.durationMs, qint64{5'400'000});
            QCOMPARE(cleared.updatedAt, clearedAt);
        }
        QVERIFY(!item(QStringLiteral("m-1"))->hasProgress());
        QVERIFY(!item(QStringLiteral("m-2"))->watched);

        // From before the clear: the clear stands where a row was, and is
        // written where none was.
        QVERIFY(!m_store->mergeWatchProgress(m_profileId, row(one, 2'000'000, clearedAt.addSecs(-60))));
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(three, 2'000'000, clearedAt.addSecs(-60))));
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, qint64{0});
        QCOMPARE(item(QStringLiteral("m-3"))->resumePositionMs, qint64{0});
        for (const CatalogStore::WatchProgressRow &stored : m_store->watchProgress(m_profileId)) {
            QCOMPARE(stored.updatedAt, clearedAt);
        }
        // After it: progress, as always.
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(one, 2'000'000, clearedAt.addSecs(60))));
        QCOMPARE(item(QStringLiteral("m-1"))->resumePositionMs, qint64{2'000'000});
        // Another profile never cleared anything.
        QVERIFY(m_store->mergeWatchProgress(QStringLiteral("local-other"),
                                            row(two, 2'000'000, clearedAt.addSecs(-60))));
        QCOMPARE(m_store->watchProgress(QStringLiteral("local-other")).value(0).positionMs,
                 qint64{2'000'000});

        // A server paired after the clear keeps its own history.
        const QString later = QStringLiteral("5b8e0f3a-1c2d-4e6f-9a7b-3d4c5e6f7a8b");
        RemoteTitle film;
        film.remoteId = QStringLiteral("m-9");
        film.kind = QStringLiteral("movie");
        film.title = QStringLiteral("Nine");
        film.year = 2009;
        QVERIFY(m_store->applyRemoteCatalog(later, RemoteCatalogPage{.cursor = QStringLiteral("1"),
                                                                     .titles = {film},
                                                                     .removed = {}}));
        const QString nine = remoteMediaId(later, QStringLiteral("m-9"));
        const auto stored = [this](const QString &mediaId) {
            for (const CatalogStore::WatchProgressRow &candidate : m_store->watchProgress(m_profileId)) {
                if (candidate.mediaId == mediaId) {
                    return candidate;
                }
            }
            return CatalogStore::WatchProgressRow{};
        };
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(nine, 2'000'000, clearedAt.addSecs(-60))));
        QCOMPARE(stored(nine).positionMs, qint64{2'000'000});
        QCOMPARE(stored(nine).updatedAt, clearedAt.addSecs(-60));

        // A row stamped ahead of this clock (another device's, through a
        // server) is cleared a millisecond after its own time, so the clear
        // is newer than every copy of it. The next clear reaches the server
        // paired since.
        const QDateTime ahead = QDateTime::currentDateTimeUtc().addSecs(3600);
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(two, 2'000'000, ahead)));
        m_store->clearWatchHistory(m_profileId);
        QCOMPARE(stored(two).positionMs, qint64{0});
        QCOMPARE(stored(two).updatedAt, ahead.addMSecs(1));
        QCOMPARE(stored(nine).positionMs, qint64{0});
        const QDateTime clearedAgain = stored(nine).updatedAt;
        QVERIFY(clearedAgain >= clearedAt);
        QVERIFY(clearedAgain < ahead);
        QVERIFY(!m_store->mergeWatchProgress(m_profileId, row(nine, 2'000'000, clearedAgain.addSecs(-1))));
        QCOMPARE(stored(nine).positionMs, qint64{0});

        // A server's record goes with the server.
        const QString recordsOfLater =
            QStringLiteral("SELECT count(*) FROM watch_history_cleared WHERE library_root_id = '%1'")
                .arg(later);
        QCOMPARE(scalar(AppPaths::catalogFile(), recordsOfLater), 1);
        m_store->removeRemoteServer(later);
        QCOMPARE(scalar(AppPaths::catalogFile(), recordsOfLater), 0);

        m_store->deleteWatchProgress(m_profileId);
        QVERIFY(m_store->watchProgress(m_profileId).isEmpty());
        QVERIFY(m_store->mergeWatchProgress(m_profileId, row(three, 2'000'000, clearedAt.addSecs(-60))));
        QCOMPARE(item(QStringLiteral("m-3"))->resumePositionMs, qint64{2'000'000});
        QCOMPARE(m_store->watchProgress(QStringLiteral("local-other")).size(), 1);
    }

    // Progress on more titles than one request carries goes out in batches,
    // oldest first, all in the same sync; none is skipped, and a later push
    // sends only what changed after.
    void everyProgressRowReachesTheServer()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        constexpr int kTitles = 1'203;
        QJsonArray titles;
        for (int index = 0; index < kTitles; ++index) {
            QJsonObject movie = api.movie(QStringLiteral("m-%1").arg(index),
                                          QStringLiteral("Film %1").arg(index), 1990);
            movie.insert(QStringLiteral("artwork"), QJsonObject());
            titles.append(movie);
        }
        api.titles = titles;
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        // Recorded newest-first by id, so id order and time order disagree.
        const QDateTime base = QDateTime::fromString(QStringLiteral("2026-12-01T10:00:00.000Z"),
                                                     Qt::ISODateWithMs);
        for (int index = 0; index < kTitles; ++index) {
            QVERIFY(m_store->mergeWatchProgress(
                m_profileId,
                CatalogStore::WatchProgressRow{
                    .mediaId = remoteMediaId(kServer, QStringLiteral("m-%1").arg(index)),
                    .positionMs = 600'000 + index,
                    .durationMs = 5'400'000,
                    .completed = false,
                    .updatedAt = base.addSecs(kTitles - index)}));
        }
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        QCOMPARE(api.watch[QStringLiteral("srv-main")].size(), kTitles);
        int puts = 0;
        for (const MockMediaApi::Logged &request :
             api.requests(QStringLiteral("/api/v1/profiles/srv-main/watch-state"))) {
            puts += request.method == "PUT" ? 1 : 0;
        }
        QCOMPARE(puts, 3);

        // One more recording: the push between syncs sends it alone.
        m_store->recordWatchProgress(m_profileId, remoteMediaId(kServer, QStringLiteral("m-7")),
                                     2'000'000, 5'400'000, false);
        const qsizetype before = api.log.size();
        m_sync->schedulePush(kServer);
        QTRY_COMPARE_WITH_TIMEOUT(api.watch[QStringLiteral("srv-main")]
                                      .value(QStringLiteral("m-7"))
                                      .value(QStringLiteral("position_ms"))
                                      .toInteger(),
                                  2'000'000, 10'000);
        const QJsonArray sent = QJsonDocument::fromJson(api.log.at(before).body)
                                    .object()
                                    .value(QStringLiteral("entries"))
                                    .toArray();
        QCOMPARE(sent.size(), 1);
    }

    // A Kids profile sees a remote title only when both the server and the
    // local rule say it may: a title the server calls Adult stays hidden
    // even when the metadata that reached here looks like a family film.
    void kidsGateTakesTheStricterAnswer()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject adult = api.movie(QStringLiteral("m-adult"), QStringLiteral("Toy Parade"), 2004,
                                      QStringLiteral("adult"), QStringLiteral("G"));
        QJsonObject kids = api.movie(QStringLiteral("m-kids"), QStringLiteral("Puppet Days"), 2005,
                                     QStringLiteral("kids"), QStringLiteral("G"));
        api.titles = QJsonArray{adult, kids};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        const QVector<MediaItem> visible = content_policy::filtered(0, projection());
        QStringList ids;
        for (const MediaItem &candidate : visible) {
            ids.push_back(candidate.remoteId);
        }
        QVERIFY(ids.contains(QStringLiteral("m-kids")));
        QVERIFY(!ids.contains(QStringLiteral("m-adult")));
    }

    // Tape Machine's spelling of the same contract syncs the same way.
    void tapeMachineDialectSyncs()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        api.cloudLibrary = true;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-t"), QStringLiteral("Tape Film"), 1990),
                                api.episode(QStringLiteral("e-t"), QStringLiteral("Tape Show"), 1, 1,
                                            QStringLiteral("Pilot"))};
        api.watch[QStringLiteral("srv-main")].insert(
            QStringLiteral("m-t"),
            QJsonObject{{QStringLiteral("title_id"), QStringLiteral("m-t")},
                        {QStringLiteral("position_ms"), 1'800'000},
                        {QStringLiteral("watched"), false},
                        {QStringLiteral("updated_at"), QStringLiteral("2026-12-03T08:00:00Z")}});
        const QVariantMap result = syncOnce(endpoint(api));
        QVERIFY(result.value(QStringLiteral("reachable")).toBool());
        QCOMPARE(result.value(QStringLiteral("kind")).toString(), QStringLiteral("tape-machine"));
        QVERIFY(result.value(QStringLiteral("cloudLibrary")).toBool());
        QCOMPARE(item(QStringLiteral("m-t"))->resumePositionMs, 1'800'000);
        QCOMPARE(item(QStringLiteral("e-t"))->showName, QStringLiteral("Tape Show"));
        QCOMPARE(item(QStringLiteral("m-t"))->fileSize, 1234567);
    }

    // Removing a server drops its titles, their progress and its sync state.
    void removedServerLeavesNothing()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QVERIFY(syncOnce(endpoint(api)).value(QStringLiteral("reachable")).toBool());
        m_store->recordWatchProgress(m_profileId, remoteMediaId(kServer, QStringLiteral("m-1")),
                                     600'000, 5'400'000, false);
        m_sync->forget(kServer);
        m_store->removeRemoteServer(kServer);
        QVERIFY(projection().isEmpty());
        QCOMPARE(scalar(AppPaths::catalogFile(), QStringLiteral("SELECT count(*) FROM remote_titles")), 0);
        QCOMPARE(scalar(AppPaths::catalogFile(), QStringLiteral("SELECT count(*) FROM watch_progress")), 0);
        QCOMPARE(scalar(AppPaths::catalogFile(), QStringLiteral("SELECT count(*) FROM remote_sync")), 0);
    }

    // Nothing the sync logs carries the token.
    void tokenNeverReachesTheLog()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("One"), 2001)};
        QLoggingCategory::setFilterRules(QStringLiteral("marquee.*=true"));
        gLogLines.clear();
        const QtMessageHandler previous = qInstallMessageHandler(captureLog);
        const QVariantMap result = syncOnce(endpoint(api));
        RemoteEndpoint wrong = endpoint(api);
        api.stop();
        (void)syncOnce(wrong);
        qInstallMessageHandler(previous);
        QVERIFY(result.value(QStringLiteral("reachable")).toBool());
        QVERIFY(!gLogLines.isEmpty());
        for (const QString &line : std::as_const(gLogLines)) {
            QVERIFY2(!line.contains(QString::fromUtf8(api.token)), qPrintable(line));
        }
    }
};

QTEST_GUILESS_MAIN(RemoteSyncTest)
#include "tst_remote_sync.moc"
