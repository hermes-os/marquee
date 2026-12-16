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
            // Back to a version 8 catalog: the remote tables did not exist.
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
        QCOMPARE(scalar(catalog, QStringLiteral("PRAGMA user_version")), 9);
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

        const remote::CloudJob done = remote::parseCloudJob(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("j")},
            {QStringLiteral("state"), QStringLiteral("complete")},
            {QStringLiteral("active"), false},
            {QStringLiteral("progress"), 100}});
        QVERIFY(done.succeeded);
        QCOMPARE(done.progress, 1.0);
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
