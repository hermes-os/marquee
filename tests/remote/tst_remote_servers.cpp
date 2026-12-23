#include <QtTest>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "remote/CloudLibrary.hpp"
#include "remote/RemoteServers.hpp"
#include "remote/ServerStore.hpp"
#include "MockMediaApi.hpp"

// Adding, pairing, testing, switching and removing media servers, and the
// cloud library, against a real HTTP server in this process. Every request
// is asynchronous: the event loop keeps turning while a server never answers.
namespace
{
[[nodiscard]] QByteArray fileBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

/// The longest the event loop went without running a 10 ms timer while
/// `until` was false.
template <typename Predicate>
[[nodiscard]] qint64 longestStall(Predicate until, int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    qint64 last = 0;
    qint64 longest = 0;
    QTimer ticker;
    ticker.setInterval(10);
    QObject::connect(&ticker, &QTimer::timeout, [&] {
        const qint64 now = clock.elapsed();
        longest = std::max(longest, now - last);
        last = now;
    });
    ticker.start();
    while (!until() && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return longest;
}
}

class RemoteServersTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    std::unique_ptr<ServerStore> m_store;
    std::unique_ptr<RemoteServers> m_servers;

    [[nodiscard]] QString serversFile() const { return m_dir.filePath(QStringLiteral("servers.json")); }
    [[nodiscard]] QString tokensFile() const { return m_dir.filePath(QStringLiteral("server-tokens.json")); }

    void fresh()
    {
        m_servers.reset();
        m_store.reset();
        QFile::remove(serversFile());
        QFile::remove(tokensFile());
        m_store = std::make_unique<ServerStore>(serversFile(), tokensFile());
        m_servers = std::make_unique<RemoteServers>(m_store.get());
        m_servers->setTimeoutForTest(1'500);
    }

    [[nodiscard]] QString status(const QString &id) const { return m_servers->state(id).status; }

private slots:
    void init() { fresh(); }

    void rejectsWhatIsNotAnAddress()
    {
        QVERIFY(m_servers->addServer(QStringLiteral("ftp://media.example.com")).isEmpty());
        QVERIFY(!m_servers->message().isEmpty());
        QVERIFY(m_servers->addServer(QStringLiteral("   ")).isEmpty());
        QCOMPARE(m_servers->rowCount(), 0);
    }

    // Add, pair with the code the server shows, and the token lands in its
    // own owner-only file, never in the server list.
    void pairsWithACode()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QSignalSpy changed(m_servers.get(), &RemoteServers::serversChanged);
        const QString id = m_servers->addServer(api.baseUrl(), QStringLiteral("Living Room"));
        QVERIFY(!id.isEmpty());
        QCOMPARE(m_servers->rowCount(), 1);
        QVERIFY(m_servers->addServer(api.baseUrl()).isEmpty()); // the same one again
        QTRY_COMPARE(status(id), QStringLiteral("unpaired"));
        QVERIFY(m_servers->endpoints().isEmpty());

        m_servers->startPairing(id);
        QTRY_VERIFY(m_servers->message().contains(QStringLiteral("6-digit")));
        QCOMPARE(api.requests(QStringLiteral("/api/v1/pair/start")).size(), 1);

        m_servers->pairWithCode(id, QStringLiteral("12"));
        QVERIFY(m_servers->message().contains(QStringLiteral("6 digits")));
        m_servers->pairWithCode(id, QStringLiteral("111111"));
        QTRY_VERIFY(m_servers->message().contains(QStringLiteral("not right")));
        QVERIFY(m_store->token(id).isEmpty());

        m_servers->pairWithCode(id, api.pairingCode);
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        QCOMPARE(m_store->token(id), api.token);
        const QJsonObject claim = QJsonDocument::fromJson(
            api.requests(QStringLiteral("/api/v1/pair/claim")).constLast().body).object();
        QCOMPARE(claim.value(QStringLiteral("pairing_id")).toString(), QStringLiteral("p-1"));
        QVERIFY(changed.count() >= 2);
        QCOMPARE(m_servers->endpoints().size(), 1);
        QCOMPARE(m_servers->endpoints().first().token, api.token);

        QVERIFY(!fileBytes(serversFile()).contains(api.token));
        QVERIFY(fileBytes(tokensFile()).contains(api.token));
#ifdef Q_OS_UNIX
        QCOMPARE(QFile::permissions(tokensFile())
                     & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup
                        | QFileDevice::WriteOther),
                 QFileDevice::Permissions());
#endif
        // A second store reads both files back.
        ServerStore reread(serversFile(), tokensFile());
        QCOMPARE(reread.servers().size(), 1);
        QCOMPARE(reread.servers().first().name, QStringLiteral("Living Room"));
        QCOMPARE(reread.token(id), api.token);
    }

    // Tape Machine makes codes on its own console; the device says so.
    void tapeMachineCodesComeFromItsConsole()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        QVERIFY(api.start());
        const QString id = m_servers->addServer(api.baseUrl());
        m_servers->startPairing(id);
        QTRY_VERIFY(m_servers->message().contains(QStringLiteral("console")));
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        QCOMPARE(m_servers->state(id).kind, QStringLiteral("tape-machine"));
    }

    // A server that never answers turns into a status line; the event loop
    // never stops for it.
    void deadTunnelNeverBlocks()
    {
        SilentServer silent;
        QVERIFY(silent.start());
        const QString id = m_servers->addServer(silent.baseUrl());
        m_servers->setToken(id, QStringLiteral("mq_some_token_value"));
        const qint64 stall = longestStall([&] { return status(id) == QLatin1String("unreachable"); },
                                          15'000);
        QCOMPARE(status(id), QStringLiteral("unreachable"));
        QVERIFY2(stall < 250, qPrintable(QStringLiteral("event loop stalled %1 ms").arg(stall)));
        QVERIFY(m_servers->unreachableNames().contains(QStringLiteral("127.0.0.1")));
    }

    // Something at the address answers 200, but not as a media server: a
    // tunnel's sign-in page, another service. It is never "Connected".
    void aStrayAnswerIsNotConnected()
    {
        MockMediaApi api;
        api.intercept = [](const server::HttpRequest &) -> std::optional<server::HttpResponse> {
            return server::HttpResponse::json(200, R"({"status":"ok"})");
        };
        QVERIFY(api.start());
        const QString unpaired = m_servers->addServer(api.baseUrl());
        QTRY_COMPARE(status(unpaired), QStringLiteral("error"));
        m_servers->setToken(unpaired, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(unpaired), QStringLiteral("error"));
        QVERIFY(m_servers->state(unpaired).statusText.contains(QStringLiteral("not as a media server")));
        QVERIFY(!m_servers->reachable(unpaired));

        api.intercept = nullptr;
        m_servers->testConnection(unpaired);
        QTRY_COMPARE(status(unpaired), QStringLiteral("online"));
    }

    // A token entered while the first check, made without one, is still on
    // its way: that check's answer, arriving last, is not the server's state.
    // The order the two answers arrive in is the network's (on GitHub's macOS
    // runner the first came last in four cases of this suite).
    void aLateAnswerIsNotTheState()
    {
        MockMediaApi api;
        api.hold = [](const server::HttpRequest &request) {
            return request.path == QLatin1String("/api/v1/health");
        };
        QVERIFY(api.start());
        // Long enough that the held answer is an answer, not a timeout.
        m_servers->setTimeoutForTest(15'000);
        const QString id = m_servers->addServer(api.baseUrl());
        QTRY_COMPARE(api.heldCount(), 1);
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        QVERIFY(m_servers->busy());

        api.answerHeld();
        QTRY_VERIFY(!m_servers->busy());
        QCOMPARE(api.requests(QStringLiteral("/api/v1/health")).size(), 1);
        QCOMPARE(status(id), QStringLiteral("online"));
        QVERIFY(m_servers->reachable(id));
    }

    // A token that cannot be saved is not used: the server keeps the one it
    // has, and syncs go on with it until the new one is saved.
    void aTokenThatCannotBeSavedIsNotUsed()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        const QString id = m_servers->addServer(api.baseUrl());
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(id), QStringLiteral("online"));

        // A folder where the file goes: no save succeeds, as root or not.
        QVERIFY(QFile::remove(tokensFile()));
        QVERIFY(QDir().mkpath(tokensFile() + QStringLiteral("/in-the-way")));
        const QByteArray second("mq_a_second_token_for_this_device");
        m_servers->setToken(id, QString::fromUtf8(second));
        QVERIFY(m_servers->message().contains(QStringLiteral("server-tokens.json")));
        QCOMPARE(m_store->token(id), api.token);
        QCOMPARE(m_servers->endpoints().size(), 1);
        QCOMPARE(m_servers->endpoints().constFirst().token, api.token);

        QVERIFY(QDir(tokensFile()).removeRecursively());
        m_servers->setToken(id, QString::fromUtf8(second));
        QCOMPARE(m_store->token(id), second);
        QCOMPARE(m_servers->endpoints().constFirst().token, second);
        QVERIFY(fileBytes(tokensFile()).contains(second));
    }

    // A sign-in page, say, at the address: a sync reads it as a test does,
    // as an error with what is wrong, not as a server that is away.
    void aSyncReadsAnAnswerThatIsNotAMediaServerAsATestDoes()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        const QString id = m_servers->addServer(api.baseUrl());
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(id), QStringLiteral("online"));

        m_servers->applySyncResult(
            id, {{QStringLiteral("reachable"), false},
                 {QStringLiteral("status"), 0},
                 {QStringLiteral("notAMediaServer"), true},
                 {QStringLiteral("message"), QStringLiteral("The address answers, but not as a media server.")}});
        QCOMPARE(status(id), QStringLiteral("error"));
        QCOMPARE(m_servers->state(id).statusText, QStringLiteral("The address answers, but not as a media server."));
        QVERIFY(!m_servers->reachable(id));
        QVERIFY(m_servers->unreachableNames().isEmpty());

        // No answer at all is the server being away.
        m_servers->applySyncResult(id, {{QStringLiteral("reachable"), false},
                                        {QStringLiteral("status"), 0}});
        QCOMPARE(status(id), QStringLiteral("unreachable"));
        QCOMPARE(m_servers->unreachableNames(), QStringList{QStringLiteral("127.0.0.1")});
    }

    // A server that answered 401 is not counted as paired, whatever it shows
    // after (unreachable, a redirect, switched off), until it accepts this
    // device again or is given a new token.
    void aRefusalLastsUntilTheServerAcceptsThisDeviceAgain()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        const QString id = m_servers->addServer(api.baseUrl());
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        QVERIFY(m_servers->anyPaired());

        m_servers->applySyncResult(id, {{QStringLiteral("reachable"), true},
                                        {QStringLiteral("status"), 401}});
        QCOMPARE(status(id), QStringLiteral("unpaired"));
        QVERIFY(!m_servers->anyPaired());
        // A redirect is an error, as a test reads it, and accepts nothing.
        m_servers->applySyncResult(id, {{QStringLiteral("reachable"), true},
                                        {QStringLiteral("status"), 302}});
        QCOMPARE(status(id), QStringLiteral("error"));
        QVERIFY(!m_servers->anyPaired());
        m_servers->applySyncResult(id, {{QStringLiteral("reachable"), false},
                                        {QStringLiteral("status"), 0}});
        QCOMPARE(status(id), QStringLiteral("unreachable"));
        QVERIFY(!m_servers->anyPaired());
        m_servers->setEnabled(id, false);
        QCOMPARE(status(id), QStringLiteral("disabled"));
        QVERIFY(!m_servers->anyPaired());

        // Switched on, the check finds the token accepted after all.
        m_servers->setEnabled(id, true);
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        QVERIFY(m_servers->anyPaired());

        // A token saved after a refusal has not been refused, before the
        // server answers it as after.
        m_servers->applySyncResult(id, {{QStringLiteral("reachable"), true},
                                        {QStringLiteral("status"), 401}});
        QVERIFY(!m_servers->anyPaired());
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QCOMPARE(status(id), QStringLiteral("checking"));
        QVERIFY(m_servers->anyPaired());
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        QVERIFY(m_servers->anyPaired());
    }

    void switchesOffAndRemoves()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        const QString id = m_servers->addServer(api.baseUrl());
        m_servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE(status(id), QStringLiteral("online"));
        m_servers->setEnabled(id, false);
        QCOMPARE(status(id), QStringLiteral("disabled"));
        QVERIFY(m_servers->endpoints().isEmpty());
        QVERIFY(m_servers->enabledIds().isEmpty());
        QVERIFY(!m_servers->reachable(id));
        // Switched off, it is still paired: a clear of watch history reaches it.
        QCOMPARE(m_servers->tokens(), (QHash<QString, QByteArray>{{id, api.token}}));
        m_servers->setEnabled(id, true);
        QTRY_COMPARE(status(id), QStringLiteral("online"));

        QSignalSpy removed(m_servers.get(), &RemoteServers::serverRemoved);
        m_servers->removeServer(id);
        QCOMPARE(removed.count(), 1);
        QCOMPARE(m_servers->rowCount(), 0);
        QVERIFY(m_store->token(id).isEmpty());
        QVERIFY(m_servers->tokens().isEmpty());
        QVERIFY(!fileBytes(tokensFile()).contains(api.token));
        // The server hears that this device is gone.
        QTRY_COMPARE(api.requests(QStringLiteral("/api/v1/devices/self")).size(), 1);
        QCOMPARE(api.requests(QStringLiteral("/api/v1/devices/self")).first().method, QByteArray("DELETE"));
    }

    // The cloud library appears for a connected Tape Machine and a profile
    // that is not Kids, and nowhere else.
    void cloudLibraryAppearsOnlyWhereAllowed()
    {
        MockMediaApi marquee;
        QVERIFY(marquee.start());
        CloudLibrary cloud(m_servers.get());
        const QString plain = m_servers->addServer(marquee.baseUrl());
        m_servers->setToken(plain, QString::fromUtf8(marquee.token));
        QTRY_COMPARE(status(plain), QStringLiteral("online"));
        QVERIFY(!cloud.available());

        MockMediaApi tape;
        tape.tapeMachine = true;
        tape.cloudLibrary = true;
        QVERIFY(tape.start());
        const QString id = m_servers->addServer(tape.baseUrl(), QStringLiteral("Tape"));
        m_servers->setToken(id, QString::fromUtf8(tape.token));
        QTRY_VERIFY(cloud.available());
        QCOMPARE(cloud.serverName(), QStringLiteral("Tape"));

        cloud.setProfileRestricted(true);
        QVERIFY(!cloud.available());
        cloud.search(QStringLiteral("anything"));
        QVERIFY(tape.requests(QStringLiteral("/api/v1/cloud/search")).isEmpty());
        cloud.setProfileRestricted(false);
        QVERIFY(cloud.available());

        // A server that stops answering takes it away with it.
        m_servers->applySyncResult(id, QVariantMap{{QStringLiteral("reachable"), false},
                                                   {QStringLiteral("message"), QStringLiteral("gone")}});
        QVERIFY(!cloud.available());
    }

    // Search with a year, one-select request, the live queue, cancel, and
    // the refresh a finished ingest asks for, once.
    void searchRequestAndQueue()
    {
        MockMediaApi tape;
        tape.tapeMachine = true;
        tape.cloudLibrary = true;
        QVERIFY(tape.start());
        tape.searchResults = QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("Heat")},
                        {QStringLiteral("detail"), QStringLiteral("1995")},
                        {QStringLiteral("size_bytes"), 4'000'000'000LL},
                        {QStringLiteral("request"),
                         QJsonObject{{QStringLiteral("kind"), QStringLiteral("movie")},
                                     {QStringLiteral("title"), QStringLiteral("Heat")},
                                     {QStringLiteral("year"), 1995},
                                     {QStringLiteral("magnet"), QStringLiteral("magnet:?xt=urn:btih:00")}}}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("Heat (other)")}}};
        CloudLibrary cloud(m_servers.get());
        cloud.setIntervalsForTest(50, 100);
        const QString id = m_servers->addServer(tape.baseUrl());
        m_servers->setToken(id, QString::fromUtf8(tape.token));
        QTRY_VERIFY(cloud.available());

        cloud.search(QStringLiteral("Heat 1995"));
        QTRY_COMPARE(cloud.results().size(), 2);
        const QString query = tape.requests(QStringLiteral("/api/v1/cloud/search")).constLast().query;
        QVERIFY(query.contains(QStringLiteral("q=Heat")));
        QVERIFY(query.contains(QStringLiteral("year=1995")));
        QVERIFY(query.contains(QStringLiteral("kind=movie")));
        QVERIFY(cloud.results().at(0).toMap().value(QStringLiteral("requestable")).toBool());
        QVERIFY(!cloud.results().at(1).toMap().value(QStringLiteral("requestable")).toBool());

        cloud.request(1);
        QVERIFY(tape.requests(QStringLiteral("/api/v1/cloud/requests")).isEmpty());
        cloud.request(0);
        QTRY_COMPARE(tape.requests(QStringLiteral("/api/v1/cloud/requests")).size(), 1);
        const QJsonObject sent = QJsonDocument::fromJson(
            tape.requests(QStringLiteral("/api/v1/cloud/requests")).first().body).object();
        QCOMPARE(sent.value(QStringLiteral("magnet")).toString(), QStringLiteral("magnet:?xt=urn:btih:00"));
        QTRY_COMPARE(cloud.jobs().size(), 1);
        QVERIFY(cloud.jobs().first().toMap().value(QStringLiteral("active")).toBool());

        QSignalSpy finished(&cloud, &CloudLibrary::ingestFinished);
        cloud.setWatching(true);
        QJsonObject job = tape.jobs.first().toObject();
        job.insert(QStringLiteral("state"), QStringLiteral("acquiring"));
        job.insert(QStringLiteral("progress"), 0.5);
        tape.jobs = QJsonArray{job};
        QTRY_COMPARE(cloud.jobs().first().toMap().value(QStringLiteral("progress")).toDouble(), 0.5);
        job.insert(QStringLiteral("state"), QStringLiteral("complete"));
        job.insert(QStringLiteral("active"), false);
        tape.jobs = QJsonArray{job};
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.first().first().toString(), id);
        QTest::qWait(300);
        QCOMPARE(finished.count(), 1);

        // Cancel a second job.
        cloud.request(0);
        QTRY_COMPARE(cloud.jobs().size(), 2);
        const QString second = cloud.jobs().first().toMap().value(QStringLiteral("id")).toString();
        cloud.cancel(second);
        QTRY_COMPARE(cloud.jobs().first().toMap().value(QStringLiteral("state")).toString(),
                     QStringLiteral("cancelled"));
        QCOMPARE(finished.count(), 1);
    }

    // A show is requested a season at a time, as tape-machined fetches it:
    // the show search lists TMDb shows; choosing one lists season 1's packs
    // (a `kind=tv` search naming the show's TMDb id and year), the season
    // steps from there, and a pack's request queues a tv job.
    void showsAreRequestedASeasonAtATime()
    {
        MockMediaApi tape;
        tape.tapeMachine = true;
        tape.cloudLibrary = true;
        QVERIFY(tape.start());
        tape.shows = QJsonArray{MockMediaApi::tmdbShow(QStringLiteral("Gunsmoke"), 1851, 1955),
                                MockMediaApi::tmdbShow(QStringLiteral("Gunsmoke Remake"), 9001, 0)};
        tape.seasonPacks = QStringList{QStringLiteral("Gunsmoke S01 1080p"),
                                       QStringLiteral("Gunsmoke S01 720p")};
        CloudLibrary cloud(m_servers.get());
        cloud.setIntervalsForTest(50, 100, 50);
        const QString id = m_servers->addServer(tape.baseUrl());
        m_servers->setToken(id, QString::fromUtf8(tape.token));
        QTRY_VERIFY(cloud.available());

        cloud.setSearchKind(QStringLiteral("show"));
        cloud.search(QStringLiteral("Gunsmoke"));
        QTRY_COMPARE(cloud.results().size(), 2);
        QVERIFY(tape.requests(QStringLiteral("/api/v1/cloud/search")).constLast().query.contains(
            QStringLiteral("kind=show")));
        const QVariantMap show = cloud.results().first().toMap();
        QCOMPARE(show.value(QStringLiteral("title")).toString(), QStringLiteral("Gunsmoke"));
        QCOMPARE(show.value(QStringLiteral("action")).toString(), QStringLiteral("open"));
        QVERIFY(cloud.showTitle().isEmpty());

        // Choosing it lists its first season, requestable.
        cloud.request(0);
        QVERIFY(tape.requests(QStringLiteral("/api/v1/cloud/requests")).isEmpty());
        QCOMPARE(cloud.showTitle(), QStringLiteral("Gunsmoke"));
        QCOMPARE(cloud.season(), 1);
        QTRY_COMPARE(cloud.results().size(), 2);
        QUrlQuery asked(tape.requests(QStringLiteral("/api/v1/cloud/search")).constLast().query);
        QCOMPARE(asked.queryItemValue(QStringLiteral("kind")), QStringLiteral("tv"));
        QCOMPARE(asked.queryItemValue(QStringLiteral("q")), QStringLiteral("Gunsmoke"));
        QCOMPARE(asked.queryItemValue(QStringLiteral("season")), QStringLiteral("1"));
        QCOMPARE(asked.queryItemValue(QStringLiteral("tmdb_id")), QStringLiteral("1851"));
        QCOMPARE(asked.queryItemValue(QStringLiteral("year")), QStringLiteral("1955"));
        QCOMPARE(cloud.results().first().toMap().value(QStringLiteral("action")).toString(),
                 QStringLiteral("request"));

        // A run of steps lists only the season it ends on.
        const qsizetype searchesBefore = tape.requests(QStringLiteral("/api/v1/cloud/search")).size();
        cloud.stepSeason(1);
        cloud.stepSeason(1);
        QCOMPARE(cloud.season(), 3);
        QVERIFY(cloud.results().isEmpty());
        QTRY_COMPARE(cloud.results().size(), 2);
        QCOMPARE(tape.requests(QStringLiteral("/api/v1/cloud/search")).size(), searchesBefore + 1);
        asked = QUrlQuery(tape.requests(QStringLiteral("/api/v1/cloud/search")).constLast().query);
        QCOMPARE(asked.queryItemValue(QStringLiteral("season")), QStringLiteral("3"));
        cloud.stepSeason(-5);
        QCOMPARE(cloud.season(), 1);
        QTRY_COMPARE(cloud.results().size(), 2);

        cloud.request(0);
        QTRY_COMPARE(tape.requests(QStringLiteral("/api/v1/cloud/requests")).size(), 1);
        const QJsonObject sent = QJsonDocument::fromJson(
            tape.requests(QStringLiteral("/api/v1/cloud/requests")).first().body).object();
        QCOMPARE(sent.value(QStringLiteral("kind")).toString(), QStringLiteral("tv"));
        QCOMPARE(sent.value(QStringLiteral("show")).toString(), QStringLiteral("Gunsmoke"));
        QCOMPARE(sent.value(QStringLiteral("season")).toInt(), 1);
        QCOMPARE(sent.value(QStringLiteral("tmdb_id")).toInteger(), 1851);
        QCOMPARE(sent.value(QStringLiteral("year")).toInt(), 1955);
        QTRY_COMPARE(cloud.jobs().size(), 1);
        QVERIFY(cloud.jobs().first().toMap().value(QStringLiteral("active")).toBool());

        // Back to the shows, and a show TMDb gives no year: its packs are
        // listed, and the server cannot request them, which the screen says.
        cloud.leaveShow();
        QVERIFY(cloud.showTitle().isEmpty());
        QCOMPARE(cloud.results().size(), 2);
        cloud.request(1);
        QCOMPARE(cloud.showTitle(), QStringLiteral("Gunsmoke Remake"));
        QTRY_COMPARE(cloud.results().size(), 2);
        QCOMPARE(cloud.results().first().toMap().value(QStringLiteral("action")).toString(),
                 QStringLiteral("unavailable"));
        QVERIFY(cloud.message().contains(QStringLiteral("no year")));
        cloud.request(0);
        QTest::qWait(100);
        QCOMPARE(tape.requests(QStringLiteral("/api/v1/cloud/requests")).size(), 1);

        // A new search closes the show.
        cloud.setSearchKind(QStringLiteral("movie"));
        QVERIFY(cloud.showTitle().isEmpty());
    }
};

QTEST_GUILESS_MAIN(RemoteServersTest)
#include "tst_remote_servers.moc"
