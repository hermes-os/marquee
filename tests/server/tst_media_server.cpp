#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <csignal>
#include <memory>

#include "app/AppPaths.hpp"
#include "catalog/CatalogStore.hpp"
#include "server/DeviceAuth.hpp"
#include "server/HttpServer.hpp"
#include "server/MediaLibrary.hpp"
#include "server/MediaServer.hpp"
#include "server/MediaTools.hpp"

using namespace server;

namespace
{
struct Reply
{
    int status{0};
    QByteArray body;
    QHash<QByteArray, QByteArray> headers;
    [[nodiscard]] QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
};

bool processAlive(qint64 pid)
{
    return pid > 0 && ::kill(static_cast<pid_t>(pid), 0) == 0;
}

/// The scheduler state of `pid` from /proc ('T' when stopped), or 0.
char processState(qint64 pid)
{
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QByteArray text = stat.readAll();
    const qsizetype close = text.lastIndexOf(')');
    return close > 0 && close + 2 < text.size() ? text.at(close + 2) : 0;
}

/// The start time ffprobe reports for each stream of `file`, by codec type.
QHash<QString, double> streamStarts(const QString &file)
{
    QProcess probe;
    probe.start(QStringLiteral("ffprobe"), {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"),
                                            QStringLiteral("json"), QStringLiteral("-show_streams"), file});
    probe.waitForFinished(30'000);
    QHash<QString, double> starts;
    for (const QJsonValue &value : QJsonDocument::fromJson(probe.readAllStandardOutput()).object().value(QLatin1String("streams")).toArray()) {
        const QJsonObject stream = value.toObject();
        starts.insert(stream.value(QLatin1String("codec_type")).toString(),
                      stream.value(QLatin1String("start_time")).toString().toDouble());
    }
    return starts;
}
} // namespace

/// The standalone media server over real HTTP, against a synthetic library in
/// a temporary runtime root: authentication and pairing, the path-free
/// catalog and its delta cursor, the Kids gate on every route, Range, tickets,
/// subtitles, the story map, watch-state merging, static files, and the HLS
/// encoder's lifetime.
class TestMediaServer final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void init();
    void cleanup();

    void healthIsOpenAndEverythingElseNeedsAToken();
    void aConsoleCodePairsADeviceOnce();
    void wrongCodesAreRateLimited();
    void codesExpireAndPairingsDieAfterFiveWrongCodes();
    void aPairedDeviceShowsACodeForTheNextOne();
    void tokensAreComparedInConstantTimeShape();
    void theCatalogHoldsNoPathsAndStableIds();
    void theCursorAnswersWithWhatChanged();
    void aKidsDeviceSeesOnlyKidsTitlesOnEveryRoute();
    void aKidsProfileNarrowsAFullDevice();
    void rangesAreServedAsPartialContent();
    void aTicketOpensOnlyItsOwnTitle();
    void staticFilesNeverLeaveTheWebRoot();
    void subtitlesArriveAsWebVtt();
    void onlyBandersnatchHasAStoryMap();
    void watchStateMergesByUpdatedAt();
    void progressFromBeforeAClearIsStoredAsTheClear();
    void anUnavailableRootKeepsItsTitlesButServesNothing();
    void hlsEncodersStopWhenTheClientGoesAway();
    void aFragmentedMp4KeepsTheFilmsTimeline();
    void aClientThatStopsReadingHoldsItsEncoder();
    void stoppingTheServerStopsItsEncoders();
    void unpairingFromTheCommandLineEndsAccessOnARunningServer();
    void srtBecomesWebVtt();

private:
    Reply request(const QByteArray &method, const QString &path, const QByteArray &token = {},
                  const QByteArray &body = {}, const QList<QPair<QByteArray, QByteArray>> &headers = {});
    QString pair(const QString &scope);
    void startServer();
    void waitForLibrary();
    QString titleId(const QString &title, const QByteArray &token);
    /// Opens `path` with a raw socket and reads only the response head, so
    /// the body waits unread on the server.
    std::unique_ptr<QTcpSocket> openUnread(const QString &path, const QByteArray &token);
    void makeFilm(const QString &path, int seconds, bool mkv = false);

    QTemporaryDir m_dir;
    QString m_movies;
    QString m_tv;
    std::unique_ptr<MediaServer> m_server;
    QNetworkAccessManager m_network;
    QString m_lastCode;
};

void TestMediaServer::makeFilm(const QString &path, int seconds, bool mkv)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QProcess ffmpeg;
    QStringList arguments{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                          QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                          QStringLiteral("testsrc2=s=160x90:r=10:d=%1").arg(seconds), QStringLiteral("-f"),
                          QStringLiteral("lavfi"), QStringLiteral("-i"),
                          QStringLiteral("sine=frequency=440:duration=%1").arg(seconds),
                          QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p")};
    // The MKV holds what no phone browser plays (MPEG-4 Part 2 video, AC-3
    // audio), so the server has to re-encode it and its encoder runs for a
    // while; the MP4s hold H.264 and AAC.
    if (mkv) {
        arguments << QStringLiteral("-c:v") << QStringLiteral("mpeg4") << QStringLiteral("-q:v")
                  << QStringLiteral("10") << QStringLiteral("-c:a") << QStringLiteral("ac3");
    } else {
        arguments << QStringLiteral("-c:v") << QStringLiteral("libx264") << QStringLiteral("-preset")
                  << QStringLiteral("ultrafast") << QStringLiteral("-c:a") << QStringLiteral("aac");
    }
    arguments << path;
    ffmpeg.start(QStringLiteral("ffmpeg"), arguments);
    QVERIFY(ffmpeg.waitForFinished(60'000));
    QCOMPARE(ffmpeg.exitCode(), 0);
}

void TestMediaServer::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    QVERIFY(m_dir.isValid());
    if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()
        || QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty()) {
        QFAIL("ffmpeg and ffprobe are needed to build the synthetic library and to test HLS");
    }
    m_movies = m_dir.filePath(QStringLiteral("library/Movies"));
    m_tv = m_dir.filePath(QStringLiteral("library/TV"));
    makeFilm(m_movies + QStringLiteral("/Plain Film (2001)/Plain Film (2001).mp4"), 4);
    makeFilm(m_movies + QStringLiteral("/Odd Container (1999)/Odd Container (1999).mkv"), 600, true);
    makeFilm(m_movies + QStringLiteral("/Kids/Happy Cartoon (2010)/Happy Cartoon (2010).mp4"), 3);
    makeFilm(m_movies + QStringLiteral("/Black Mirror Bandersnatch (2018)/Black Mirror Bandersnatch (2018).mp4"), 2);
    makeFilm(m_tv + QStringLiteral("/Grown Up Show/Season 1/Grown Up Show - S01E01 - Start.mp4"), 2);
    QFile poster(m_movies + QStringLiteral("/Plain Film (2001)/poster.jpg"));
    QVERIFY(poster.open(QIODevice::WriteOnly));
    poster.write("\xFF\xD8\xFF\xE0 not really a jpeg");
    poster.close();
    QFile kidsPoster(m_movies + QStringLiteral("/Kids/Happy Cartoon (2010)/poster.jpg"));
    QVERIFY(kidsPoster.open(QIODevice::WriteOnly));
    kidsPoster.write("\xFF\xD8\xFF\xE0 kids");
    kidsPoster.close();
    QFile subtitle(m_movies + QStringLiteral("/Plain Film (2001)/Plain Film (2001).en.srt"));
    QVERIFY(subtitle.open(QIODevice::WriteOnly));
    subtitle.write("\xEF\xBB\xBF" "1\r\n00:00:01,000 --> 00:00:02,500\r\nHello <b>there</b>\r\n");
    subtitle.close();
}

void TestMediaServer::cleanupTestCase()
{
    AppPaths::clearRuntimeRoot();
}

void TestMediaServer::init()
{
    const QString runtime = m_dir.filePath(QStringLiteral("runtime-%1").arg(QTest::currentTestFunction()));
    QDir(runtime).removeRecursively();
    AppPaths::setRuntimeRoot(runtime);
    startServer();
}

void TestMediaServer::cleanup()
{
    m_server.reset();
}

void TestMediaServer::startServer()
{
    ServerOptions options;
    options.name = QStringLiteral("Test");
    options.roots.movies = {m_movies};
    options.roots.tvShows = {m_tv};
    options.rescanMinutes = 0;
    options.hlsIdleTimeoutMs = 1500;
    m_server = std::make_unique<MediaServer>(options);
    connect(m_server.get(), &MediaServer::pairingCodeIssued, this,
            [this](const QString &code) { m_lastCode = code; });
    QVERIFY2(m_server->start(QHostAddress::LocalHost, 0), qPrintable(m_server->errorString()));
    waitForLibrary();
}

void TestMediaServer::waitForLibrary()
{
    QTRY_VERIFY_WITH_TIMEOUT(m_server->library().hasProjection(), 20'000);
}

Reply TestMediaServer::request(const QByteArray &method, const QString &path, const QByteArray &token,
                               const QByteArray &body, const QList<QPair<QByteArray, QByteArray>> &headers)
{
    QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server->port()) + path));
    if (!token.isEmpty()) {
        req.setRawHeader("Authorization", "Bearer " + token);
    }
    if (!body.isEmpty()) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    }
    for (const auto &[name, value] : headers) {
        req.setRawHeader(name, value);
    }
    QNetworkReply *reply = m_network.sendCustomRequest(req, method, body);
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(30'000, &loop, &QEventLoop::quit);
    loop.exec();
    Reply result;
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.body = reply->readAll();
    for (const auto &[name, value] : reply->rawHeaderPairs()) {
        result.headers.insert(name.toLower(), value);
    }
    reply->deleteLater();
    return result;
}

QString TestMediaServer::pair(const QString &scope)
{
    m_lastCode.clear();
    const Reply started = request("POST", QStringLiteral("/api/v1/pair/start"), {},
                                  QJsonDocument(QJsonObject{{QStringLiteral("device_name"), QStringLiteral("Phone")},
                                                            {QStringLiteral("scope"), scope}})
                                      .toJson());
    if (started.status != 200 || m_lastCode.isEmpty()) {
        return {};
    }
    const Reply claimed = request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                                  QJsonDocument(QJsonObject{{QStringLiteral("code"), m_lastCode},
                                                            {QStringLiteral("pairing_id"),
                                                             started.json().value(QLatin1String("pairing_id"))}})
                                      .toJson());
    return claimed.json().value(QLatin1String("token")).toString();
}

QString TestMediaServer::titleId(const QString &title, const QByteArray &token)
{
    for (const QJsonValue &value : request("GET", QStringLiteral("/api/v1/catalog"), token)
                                       .json()
                                       .value(QLatin1String("titles"))
                                       .toArray()) {
        if (value.toObject().value(QLatin1String("title")).toString() == title) {
            return value.toObject().value(QLatin1String("id")).toString();
        }
    }
    // Hidden titles are found through the library itself.
    for (const LibraryTitle &entry : m_server->library().titles()) {
        if (entry.item.title == title) {
            return entry.id;
        }
    }
    return {};
}

std::unique_ptr<QTcpSocket> TestMediaServer::openUnread(const QString &path, const QByteArray &token)
{
    auto socket = std::make_unique<QTcpSocket>();
    socket->setReadBufferSize(64 * 1024);
    socket->connectToHost(QHostAddress::LocalHost, m_server->port());
    if (!socket->waitForConnected(5'000)) {
        return {};
    }
    socket->write("GET " + path.toLatin1() + " HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer " + token + "\r\n\r\n");
    // The server runs on this thread: wait by spinning the event loop.
    QByteArray head;
    QElapsedTimer timer;
    timer.start();
    while (!head.endsWith("\r\n\r\n") && timer.elapsed() < 30'000) {
        if (socket->canReadLine()) {
            head += socket->readLine();
        } else {
            QTest::qWait(10);
        }
    }
    return head.startsWith("HTTP/1.1 200") ? std::move(socket) : nullptr;
}

void TestMediaServer::healthIsOpenAndEverythingElseNeedsAToken()
{
    const Reply health = request("GET", QStringLiteral("/api/v1/health"));
    QCOMPARE(health.status, 200);
    QCOMPARE(health.json().value(QLatin1String("server")).toString(), QStringLiteral("marquee-server"));
    for (const QString &path : {QStringLiteral("/api/v1/capabilities"), QStringLiteral("/api/v1/catalog"),
                                QStringLiteral("/api/v1/profiles"), QStringLiteral("/api/v1/cloud/jobs")}) {
        QCOMPARE(request("GET", path).status, 401);
        QCOMPARE(request("GET", path, "mq_not-a-token").status, 401);
    }
    const QString id = m_server->library().titles().constFirst().id;
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1").arg(id)).status, 401);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/artwork/%1/poster").arg(id)).status, 401);
}

void TestMediaServer::aConsoleCodePairsADeviceOnce()
{
    const Reply started = request("POST", QStringLiteral("/api/v1/pair/start"), {},
                                  R"({"device_name":"Tablet","scope":"full"})");
    QCOMPARE(started.status, 200);
    QCOMPARE(started.json().value(QLatin1String("approval")).toString(), QStringLiteral("server-console"));
    // The code goes to the console, never to the device asking.
    QVERIFY(!started.json().contains(QLatin1String("code")));
    QCOMPARE(m_lastCode.size(), 6);
    const QString pairingId = started.json().value(QLatin1String("pairing_id")).toString();
    const QString wrong = m_lastCode == QLatin1String("000000") ? QStringLiteral("000001") : QStringLiteral("000000");
    QCOMPARE(request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                     QStringLiteral(R"({"code":"%1","pairing_id":"%2"})").arg(wrong, pairingId).toUtf8())
                 .status,
             401);
    const Reply claimed = request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                                  QStringLiteral(R"({"code":"%1","pairing_id":"%2"})").arg(m_lastCode, pairingId).toUtf8());
    QCOMPARE(claimed.status, 200);
    const QByteArray token = claimed.json().value(QLatin1String("token")).toString().toLatin1();
    QVERIFY(token.startsWith("mq_"));
    const Reply capabilities = request("GET", QStringLiteral("/api/v1/capabilities"), token);
    QCOMPARE(capabilities.status, 200);
    QCOMPARE(capabilities.json().value(QLatin1String("scope")).toString(), QStringLiteral("full"));
    QCOMPARE(capabilities.json().value(QLatin1String("cloud_library")).toBool(true), false);
    QCOMPARE(capabilities.json().value(QLatin1String("kind")).toString(), QStringLiteral("marquee-server"));
    // Used once.
    QCOMPARE(request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                     QStringLiteral(R"({"code":"%1","pairing_id":"%2"})").arg(m_lastCode, pairingId).toUtf8())
                 .status,
             410);
    // The token itself is never stored.
    QFile devices(QDir(AppPaths::dataDirectory()).filePath(QStringLiteral("server/devices.json")));
    QVERIFY(devices.open(QIODevice::ReadOnly));
    QVERIFY(!devices.readAll().contains(token.mid(3)));
    QVERIFY(devices.permissions().testFlag(QFileDevice::ReadOwner));
    QVERIFY(!devices.permissions().testFlag(QFileDevice::ReadOther));
}

void TestMediaServer::wrongCodesAreRateLimited()
{
    const Reply started = request("POST", QStringLiteral("/api/v1/pair/start"), {}, R"({"scope":"full"})");
    const QString right = m_lastCode;
    const QString wrong = right == QLatin1String("123456") ? QStringLiteral("654321") : QStringLiteral("123456");
    for (int attempt = 0; attempt < 5; ++attempt) {
        QCOMPARE(request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                         QStringLiteral(R"({"code":"%1"})").arg(wrong).toUtf8())
                     .status,
                 401);
    }
    const Reply limited = request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                                  QStringLiteral(R"({"code":"%1"})").arg(right).toUtf8());
    QCOMPARE(limited.status, 429);
    QVERIFY(limited.headers.value("retry-after").toInt() > 0);
    QCOMPARE(request("POST", QStringLiteral("/api/v1/pair/claim"), {}, R"({"code":"12a456"})").status, 429);
    Q_UNUSED(started);
}

void TestMediaServer::codesExpireAndPairingsDieAfterFiveWrongCodes()
{
    DeviceAuth auth(m_dir.filePath(QStringLiteral("auth-expiry")));
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QHostAddress peer(QStringLiteral("192.0.2.10"));
    auto started = auth.startPairing(QStringLiteral("TV"), Scope::Kids, peer, now, nullptr);
    QVERIFY(started);
    QCOMPARE(auth.claim(started->code, started->pairingId, {}, peer, now.addSecs(301)).status,
             DeviceAuth::ClaimStatus::Expired);

    started = auth.startPairing(QStringLiteral("TV"), Scope::Kids, peer, now, nullptr);
    const QString wrong = started->code == QLatin1String("999999") ? QStringLiteral("999998") : QStringLiteral("999999");
    // Different peers, so the per-peer limit is not what stops it.
    for (int attempt = 0; attempt < 5; ++attempt) {
        const QHostAddress other(QStringLiteral("192.0.2.%1").arg(20 + attempt));
        QCOMPARE(auth.claim(wrong, started->pairingId, {}, other, now).status, DeviceAuth::ClaimStatus::WrongCode);
    }
    QCOMPARE(auth.claim(started->code, started->pairingId, {}, QHostAddress(QStringLiteral("192.0.2.40")), now).status,
             DeviceAuth::ClaimStatus::Expired);

    started = auth.startPairing(QStringLiteral("TV"), Scope::Kids, peer, now, nullptr);
    const auto paired = auth.claim(started->code, {}, QStringLiteral("Living room"), QHostAddress(QStringLiteral("192.0.2.41")), now);
    QCOMPARE(paired.status, DeviceAuth::ClaimStatus::Paired);
    QCOMPARE(paired.device.scope, Scope::Kids);
    QCOMPARE(paired.device.name, QStringLiteral("Living room"));
}

void TestMediaServer::aPairedDeviceShowsACodeForTheNextOne()
{
    const QByteArray full = pair(QStringLiteral("full")).toLatin1();
    QVERIFY(!full.isEmpty());
    m_lastCode.clear();
    const Reply shown = request("POST", QStringLiteral("/api/v1/pair/start"), full, R"({"scope":"kids"})");
    QCOMPARE(shown.status, 200);
    QCOMPARE(shown.json().value(QLatin1String("code")).toString().size(), 6);
    QVERIFY(m_lastCode.isEmpty());
    const Reply claimed = request("POST", QStringLiteral("/api/v1/pair/claim"), {},
                                  QStringLiteral(R"({"code":"%1"})")
                                      .arg(shown.json().value(QLatin1String("code")).toString())
                                      .toUtf8());
    QCOMPARE(claimed.status, 200);
    QCOMPARE(claimed.json().value(QLatin1String("scope")).toString(), QStringLiteral("kids"));
    // A Kids device can only bring in Kids devices.
    const QByteArray kids = claimed.json().value(QLatin1String("token")).toString().toLatin1();
    const Reply fromKids = request("POST", QStringLiteral("/api/v1/pair/start"), kids, R"({"scope":"full"})");
    QCOMPARE(fromKids.json().value(QLatin1String("scope")).toString(), QStringLiteral("kids"));
    // Revoking a device ends its token.
    QCOMPARE(request("DELETE", QStringLiteral("/api/v1/devices/self"), kids).status, 200);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/capabilities"), kids).status, 401);
}

void TestMediaServer::tokensAreComparedInConstantTimeShape()
{
    QVERIFY(constantTimeEquals("abc", "abc"));
    QVERIFY(!constantTimeEquals("abc", "abd"));
    QVERIFY(!constantTimeEquals("abc", "abcd"));
    QVERIFY(!constantTimeEquals("", "a"));
    QVERIFY(constantTimeEquals("", ""));
}

void TestMediaServer::theCatalogHoldsNoPathsAndStableIds()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const Reply catalog = request("GET", QStringLiteral("/api/v1/catalog"), token);
    QCOMPARE(catalog.status, 200);
    QVERIFY(!catalog.body.contains(m_dir.path().toUtf8()));
    QVERIFY(!catalog.body.contains("Movies/"));
    const QJsonObject json = catalog.json();
    QCOMPARE(json.value(QLatin1String("full")).toBool(), true);
    QCOMPARE(json.value(QLatin1String("titles")).toArray().size(), 5);
    QCOMPARE(json.value(QLatin1String("shows")).toArray().size(), 1);
    for (const QJsonValue &value : json.value(QLatin1String("titles")).toArray()) {
        const QString id = value.toObject().value(QLatin1String("id")).toString();
        QVERIFY2(QRegularExpression(QStringLiteral("^[me]-[0-9a-f]{16}$")).match(id).hasMatch(), qPrintable(id));
    }

    // The same library mounted elsewhere, under another catalog's root ids,
    // names every title the same.
    MediaItem movie;
    movie.id = QStringLiteral("catalog-a");
    movie.libraryRootId = QStringLiteral("root-a");
    movie.relativePath = QStringLiteral("Alien (1979)/Alien.mkv");
    movie.absolutePath = QStringLiteral("/mnt/a/Alien (1979)/Alien.mkv");
    movie.title = QStringLiteral("Alien");
    movie.sortTitle = QStringLiteral("alien");
    movie.mediaKind = QStringLiteral("movie");
    MediaItem episode = movie;
    episode.id = QStringLiteral("catalog-b");
    episode.relativePath = QStringLiteral("Show/Season 2/Show - S02E03.mkv");
    episode.showName = QStringLiteral("Show");
    episode.seasonNumber = 2;
    episode.episodeNumber = 3;
    episode.mediaKind = QStringLiteral("episode");
    MediaLibrary first;
    first.replace({movie, episode}, {});
    MediaItem movedMovie = movie;
    movedMovie.id = QStringLiteral("catalog-x");
    movedMovie.libraryRootId = QStringLiteral("root-x");
    movedMovie.absolutePath = QStringLiteral("/media/b/Alien (1979)/Alien.mkv");
    MediaItem movedEpisode = episode;
    movedEpisode.libraryRootId = QStringLiteral("root-x");
    movedEpisode.relativePath = QStringLiteral("TV/Show/Season 2/show.s02e03.mkv");
    MediaLibrary second;
    second.replace({movedEpisode, movedMovie}, {});
    QCOMPARE(second.titles().size(), 2);
    for (const LibraryTitle &title : first.titles()) {
        QVERIFY2(second.title(title.id) != nullptr, qPrintable(title.id));
    }
}

void TestMediaServer::theCursorAnswersWithWhatChanged()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString cursor = request("GET", QStringLiteral("/api/v1/catalog"), token).json().value(QLatin1String("cursor")).toString();
    const Reply unchanged = request("GET", QStringLiteral("/api/v1/catalog?cursor=") + cursor, token);
    QCOMPARE(unchanged.json().value(QLatin1String("full")).toBool(), false);
    QCOMPARE(unchanged.json().value(QLatin1String("titles")).toArray().size(), 0);
    QCOMPARE(unchanged.json().value(QLatin1String("cursor")).toString(), cursor);

    const QString added = m_movies + QStringLiteral("/Late Arrival (2020)/Late Arrival (2020).mp4");
    makeFilm(added, 2);
    QSignalSpy updated(m_server.get(), &MediaServer::libraryUpdated);
    m_server->rescan();
    QVERIFY(updated.wait(20'000));
    const Reply delta = request("GET", QStringLiteral("/api/v1/catalog?cursor=") + cursor, token);
    QCOMPARE(delta.json().value(QLatin1String("full")).toBool(), false);
    const QJsonArray titles = delta.json().value(QLatin1String("titles")).toArray();
    QCOMPARE(titles.size(), 1);
    QCOMPARE(titles.at(0).toObject().value(QLatin1String("title")).toString(), QStringLiteral("Late Arrival"));
    const QString addedId = titles.at(0).toObject().value(QLatin1String("id")).toString();
    const QString next = delta.json().value(QLatin1String("cursor")).toString();
    QVERIFY(next != cursor);

    QVERIFY(QDir(QFileInfo(added).absolutePath()).removeRecursively());
    m_server->rescan();
    QVERIFY(updated.wait(20'000));
    const Reply removal = request("GET", QStringLiteral("/api/v1/catalog?cursor=") + next, token);
    QCOMPARE(removal.json().value(QLatin1String("removed")).toArray(), QJsonArray{addedId});

    // A cursor from another server run, or garbage, gets the whole catalog.
    for (const QString &stale : {QStringLiteral("zzz.3"), QStringLiteral("garbage"),
                                 cursor.section(QLatin1Char('.'), 0, 0) + QStringLiteral(".999999")}) {
        QCOMPARE(request("GET", QStringLiteral("/api/v1/catalog?cursor=") + stale, token)
                     .json()
                     .value(QLatin1String("full"))
                     .toBool(),
                 true);
    }
}

void TestMediaServer::aKidsDeviceSeesOnlyKidsTitlesOnEveryRoute()
{
    const QByteArray full = pair(QStringLiteral("full")).toLatin1();
    const QByteArray kids = pair(QStringLiteral("kids")).toLatin1();
    QVERIFY(!kids.isEmpty());
    const QString adult = titleId(QStringLiteral("Plain Film"), full);
    const QString cartoon = titleId(QStringLiteral("Happy Cartoon"), full);
    const QString story = titleId(QStringLiteral("Black Mirror Bandersnatch"), full);
    QVERIFY(!adult.isEmpty() && !cartoon.isEmpty() && !story.isEmpty());

    const QJsonObject catalog = request("GET", QStringLiteral("/api/v1/catalog"), kids).json();
    QCOMPARE(catalog.value(QLatin1String("titles")).toArray().size(), 1);
    QCOMPARE(catalog.value(QLatin1String("titles")).toArray().at(0).toObject().value(QLatin1String("id")).toString(), cartoon);
    QCOMPARE(catalog.value(QLatin1String("shows")).toArray().size(), 0);

    // Direct lookups of a hidden title answer exactly as a missing one.
    for (const QString &path : {QStringLiteral("/api/v1/stream/%1"), QStringLiteral("/api/v1/stream/%1/info"),
                                QStringLiteral("/api/v1/artwork/%1/poster"), QStringLiteral("/api/v1/subtitles/%1"),
                                QStringLiteral("/api/v1/subtitles/%1/0.vtt"),
                                QStringLiteral("/api/v1/stream/%1/hls/master.m3u8")}) {
        QCOMPARE(request("GET", path.arg(adult), kids).status, 404);
        QCOMPARE(request("GET", path.arg(QStringLiteral("m-0000000000000000")), kids).status, 404);
    }
    QCOMPARE(request("POST", QStringLiteral("/api/v1/stream/%1/ticket").arg(adult), kids).status, 404);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/story/%1").arg(story), kids).status, 404);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1").arg(cartoon), kids).status, 200);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/artwork/%1/poster").arg(cartoon), kids).status, 200);

    const QJsonArray profiles = request("GET", QStringLiteral("/api/v1/profiles"), kids).json().value(QLatin1String("profiles")).toArray();
    QCOMPARE(profiles.size(), 1);
    QCOMPARE(profiles.at(0).toObject().value(QLatin1String("maturity")).toString(), QStringLiteral("kids"));
    QString adultProfile;
    for (const QJsonValue &value : request("GET", QStringLiteral("/api/v1/profiles"), full).json().value(QLatin1String("profiles")).toArray()) {
        if (value.toObject().value(QLatin1String("maturity")).toString() == QLatin1String("adult")) {
            adultProfile = value.toObject().value(QLatin1String("id")).toString();
        }
    }
    QVERIFY(!adultProfile.isEmpty());
    QCOMPARE(request("GET", QStringLiteral("/api/v1/profiles/%1/watch-state").arg(adultProfile), kids).status, 403);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/catalog"), kids, {}, {{"X-Marquee-Profile", adultProfile.toUtf8()}}).status, 403);
    // Cloud acquisition is refused to a Kids device whatever the server is.
    QCOMPARE(request("GET", QStringLiteral("/api/v1/cloud/search?q=a"), kids).status, 403);
    QCOMPARE(request("POST", QStringLiteral("/api/v1/cloud/requests"), kids, R"({"id":"x"})").status, 403);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/cloud/jobs"), full).status, 404);

    // A ticket a full device got for an adult title does not widen a Kids
    // device: tickets are bound to their device and title.
    const QString ticket = request("POST", QStringLiteral("/api/v1/stream/%1/ticket").arg(adult), full).json().value(QLatin1String("ticket")).toString();
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1?ticket=%2").arg(cartoon, ticket)).status, 401);
}

void TestMediaServer::aKidsProfileNarrowsAFullDevice()
{
    const QByteArray full = pair(QStringLiteral("full")).toLatin1();
    QString kidsProfile;
    for (const QJsonValue &value : request("GET", QStringLiteral("/api/v1/profiles"), full).json().value(QLatin1String("profiles")).toArray()) {
        if (value.toObject().value(QLatin1String("kids")).toBool()) {
            kidsProfile = value.toObject().value(QLatin1String("id")).toString();
        }
    }
    QVERIFY(!kidsProfile.isEmpty());
    const QList<QPair<QByteArray, QByteArray>> asKids{{"X-Marquee-Profile", kidsProfile.toUtf8()}};
    const QJsonObject catalog = request("GET", QStringLiteral("/api/v1/catalog"), full, {}, asKids).json();
    QCOMPARE(catalog.value(QLatin1String("titles")).toArray().size(), 1);
    const QString adult = titleId(QStringLiteral("Plain Film"), full);
    QCOMPARE(request("POST", QStringLiteral("/api/v1/stream/%1/ticket").arg(adult), full, {}, asKids).status, 404);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/catalog"), full, {}, {{"X-Marquee-Profile", "no-such-profile"}}).status, 404);
}

void TestMediaServer::rangesAreServedAsPartialContent()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString id = titleId(QStringLiteral("Plain Film"), token);
    const QString path = QStringLiteral("/api/v1/stream/%1").arg(id);
    const qint64 size = QFileInfo(m_movies + QStringLiteral("/Plain Film (2001)/Plain Film (2001).mp4")).size();

    const Reply whole = request("GET", path, token);
    QCOMPARE(whole.status, 200);
    QCOMPARE(whole.body.size(), size);
    QCOMPARE(whole.headers.value("accept-ranges"), QByteArray("bytes"));
    QCOMPARE(whole.headers.value("content-type"), QByteArray("video/mp4"));

    const Reply first = request("GET", path, token, {}, {{"Range", "bytes=0-99"}});
    QCOMPARE(first.status, 206);
    QCOMPARE(first.body, whole.body.left(100));
    QCOMPARE(first.headers.value("content-range"), "bytes 0-99/" + QByteArray::number(size));

    const Reply tail = request("GET", path, token, {}, {{"Range", "bytes=-10"}});
    QCOMPARE(tail.status, 206);
    QCOMPARE(tail.body, whole.body.right(10));

    const Reply open = request("GET", path, token, {}, {{"Range", "bytes=100-"}});
    QCOMPARE(open.body, whole.body.mid(100));

    const Reply outside = request("GET", path, token, {}, {{"Range", "bytes=" + QByteArray::number(size) + "-"}});
    QCOMPARE(outside.status, 416);
    QCOMPARE(outside.headers.value("content-range"), "bytes */" + QByteArray::number(size));

    const Reply head = request("HEAD", path, token);
    QCOMPARE(head.status, 200);
    QCOMPARE(head.headers.value("content-length").toLongLong(), size);
    QVERIFY(head.body.isEmpty());

    const Reply cached = request("GET", path, token, {}, {{"If-None-Match", whole.headers.value("etag")}});
    QCOMPARE(cached.status, 304);
}

void TestMediaServer::aTicketOpensOnlyItsOwnTitle()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString film = titleId(QStringLiteral("Plain Film"), token);
    const QString other = titleId(QStringLiteral("Odd Container"), token);
    const QJsonObject granted = request("POST", QStringLiteral("/api/v1/stream/%1/ticket").arg(film), token).json();
    const QString ticket = granted.value(QLatin1String("ticket")).toString();
    QVERIFY(!ticket.isEmpty());
    QVERIFY(granted.value(QLatin1String("stream_url")).toString().contains(ticket));
    QCOMPARE(request("GET", granted.value(QLatin1String("stream_url")).toString(), {}, {}, {{"Range", "bytes=0-9"}}).status, 206);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/subtitles/%1?ticket=%2").arg(film, ticket)).status, 200);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1?ticket=%2").arg(other, ticket)).status, 401);
    // A ticket opens a title's media, never the library.
    QCOMPARE(request("GET", QStringLiteral("/api/v1/catalog?ticket=%1").arg(ticket)).status, 401);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/profiles?ticket=%1").arg(ticket)).status, 401);
    QString tampered = ticket;
    tampered[tampered.size() - 2] = tampered.at(tampered.size() - 2) == QLatin1Char('A') ? QLatin1Char('B') : QLatin1Char('A');
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1?ticket=%2").arg(film, tampered)).status, 401);
    QCOMPARE(request("DELETE", QStringLiteral("/api/v1/devices/self"), token).status, 200);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1?ticket=%2").arg(film, ticket)).status, 401);
}

void TestMediaServer::staticFilesNeverLeaveTheWebRoot()
{
    const Reply index = request("GET", QStringLiteral("/"));
    QCOMPARE(index.status, 200);
    QVERIFY(index.body.contains("<main id=\"main\""));
    QVERIFY(index.headers.value("content-security-policy").contains("script-src 'self'"));
    QCOMPARE(request("GET", QStringLiteral("/manifest.webmanifest")).headers.value("content-type"),
             QByteArray("application/manifest+json"));
    QCOMPARE(request("GET", QStringLiteral("/sw.js")).status, 200);
    QCOMPARE(request("GET", QStringLiteral("/js/app.js")).status, 200);
    for (const QString &path : {QStringLiteral("/../../etc/passwd"), QStringLiteral("/%2e%2e/%2e%2e/etc/passwd"),
                                QStringLiteral("/js/..%2f..%2f..%2fetc%2fpasswd"), QStringLiteral("/..%5c..%5cetc%5cpasswd"),
                                QStringLiteral("/.hidden.js"), QStringLiteral("/js/missing.js"),
                                QStringLiteral("/index.html%00.js")}) {
        const Reply reply = request("GET", path);
        QVERIFY2(reply.status == 404 || reply.status == 400, qPrintable(path + QStringLiteral(" answered %1").arg(reply.status)));
        QVERIFY(!reply.body.contains("root:"));
    }
    QCOMPARE(request("POST", QStringLiteral("/index.html")).status, 405);
}

void TestMediaServer::subtitlesArriveAsWebVtt()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString film = titleId(QStringLiteral("Plain Film"), token);
    const QJsonArray list = request("GET", QStringLiteral("/api/v1/subtitles/%1").arg(film), token).json().value(QLatin1String("subtitles")).toArray();
    QCOMPARE(list.size(), 1);
    QCOMPARE(list.at(0).toObject().value(QLatin1String("label")).toString(), QStringLiteral("English"));
    QVERIFY(!list.at(0).toObject().contains(QLatin1String("path")));
    const Reply vtt = request("GET", QStringLiteral("/api/v1/subtitles/%1/0.vtt").arg(film), token);
    QCOMPARE(vtt.status, 200);
    QVERIFY(vtt.headers.value("content-type").startsWith("text/vtt"));
    QVERIFY(vtt.body.startsWith("WEBVTT\n\n"));
    QVERIFY(vtt.body.contains("00:00:01.000 --> 00:00:02.500"));
    const Reply srt = request("GET", QStringLiteral("/api/v1/subtitles/%1/0.srt").arg(film), token);
    QCOMPARE(srt.status, 200);
    QVERIFY(srt.body.contains("00:00:01,000"));
    QCOMPARE(request("GET", QStringLiteral("/api/v1/subtitles/%1/1.vtt").arg(film), token).status, 404);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/subtitles/%1/../../x.vtt").arg(film), token).status, 404);
}

void TestMediaServer::onlyBandersnatchHasAStoryMap()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString story = titleId(QStringLiteral("Black Mirror Bandersnatch"), token);
    const Reply map = request("GET", QStringLiteral("/api/v1/story/%1").arg(story), token);
    QCOMPARE(map.status, 200);
    QCOMPARE(map.json().value(QLatin1String("initialSegment")).toString(), QStringLiteral("1A"));
    QCOMPARE(map.json().value(QLatin1String("title_id")).toString(), story);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/story/%1").arg(titleId(QStringLiteral("Plain Film"), token)), token).status, 404);
}

void TestMediaServer::watchStateMergesByUpdatedAt()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    QString main;
    QString kidsProfile;
    for (const QJsonValue &value : request("GET", QStringLiteral("/api/v1/profiles"), token).json().value(QLatin1String("profiles")).toArray()) {
        (value.toObject().value(QLatin1String("kids")).toBool() ? kidsProfile : main) = value.toObject().value(QLatin1String("id")).toString();
    }
    const QString film = titleId(QStringLiteral("Plain Film"), token);
    const QString path = QStringLiteral("/api/v1/profiles/%1/watch-state").arg(main);
    const QDateTime base = QDateTime::currentDateTimeUtc().addSecs(-3600);
    const auto entry = [&](qint64 position, const QDateTime &at, bool watched = false) {
        return QJsonObject{{QStringLiteral("id"), film},
                           {QStringLiteral("position_ms"), position},
                           {QStringLiteral("duration_ms"), qint64{2 * 60 * 60 * 1000}},
                           {QStringLiteral("watched"), watched},
                           {QStringLiteral("updated_at"), at.toString(Qt::ISODateWithMs)}};
    };
    const auto put = [&](const QJsonArray &entries) {
        return request("PUT", path, token, QJsonDocument(QJsonObject{{QStringLiteral("entries"), entries}}).toJson()).json();
    };

    QCOMPARE(put({entry(30 * 60 * 1000, base)}).value(QLatin1String("applied")).toArray().size(), 1);
    // Older: stale. The same again: a no-op.
    QJsonObject stale = put({entry(10 * 60 * 1000, base.addSecs(-60))});
    QCOMPARE(stale.value(QLatin1String("ignored")).toArray().at(0).toObject().value(QLatin1String("reason")).toString(), QStringLiteral("stale"));
    QCOMPARE(put({entry(30 * 60 * 1000, base)}).value(QLatin1String("applied")).toArray().size(), 0);
    // A glance is not a resume point.
    QCOMPARE(put({entry(30 * 1000, base.addSecs(60))}).value(QLatin1String("ignored")).toArray().at(0).toObject().value(QLatin1String("reason")).toString(),
             QStringLiteral("not_a_resume_point"));
    // 90 % in is watched, and a watched title resumes from zero.
    const QJsonObject watched = put({entry(qint64{2 * 60 * 60 * 1000} * 95 / 100, base.addSecs(120))});
    const QJsonObject row = watched.value(QLatin1String("entries")).toArray().at(0).toObject();
    QCOMPARE(row.value(QLatin1String("watched")).toBool(), true);
    QCOMPARE(row.value(QLatin1String("position_ms")).toInteger(), 0);
    // A clock far ahead does not win forever.
    put({entry(40 * 60 * 1000, base.addYears(5))});
    const QJsonArray entries = request("GET", path, token).json().value(QLatin1String("entries")).toArray();
    QCOMPARE(entries.size(), 1);
    QVERIFY(QDateTime::fromString(entries.at(0).toObject().value(QLatin1String("updated_at")).toString(), Qt::ISODateWithMs)
            <= QDateTime::currentDateTimeUtc());
    QCOMPARE(entries.at(0).toObject().value(QLatin1String("position_ms")).toInteger(), 40 * 60 * 1000);
    // Another profile's state is its own, and the Kids profile cannot record
    // a title it may not see.
    QCOMPARE(request("GET", QStringLiteral("/api/v1/profiles/%1/watch-state").arg(kidsProfile), token).json().value(QLatin1String("entries")).toArray().size(), 0);
    const QJsonObject kidsPut = request("PUT", QStringLiteral("/api/v1/profiles/%1/watch-state").arg(kidsProfile), token,
                                        QJsonDocument(QJsonObject{{QStringLiteral("entries"), QJsonArray{entry(40 * 60 * 1000, base)}}}).toJson()).json();
    QCOMPARE(kidsPut.value(QLatin1String("ignored")).toArray().at(0).toObject().value(QLatin1String("reason")).toString(), QStringLiteral("unknown_title"));
    QCOMPARE(request("PUT", path, token, "not json").status, 400);
    // The desktop reads the same rows.
    CatalogStore store(AppPaths::catalogFile());
    const auto rows = store.watchProgress(main);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.at(0).positionMs, 40 * 60 * 1000);
}

// The desktop sharing this data root clears a profile's history: progress a
// device made before the clear and sends afterwards is stored as the clear,
// which the answer and every later read show, and progress after it is kept.
void TestMediaServer::progressFromBeforeAClearIsStoredAsTheClear()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    QString main;
    for (const QJsonValue &value : request("GET", QStringLiteral("/api/v1/profiles"), token).json().value(QLatin1String("profiles")).toArray()) {
        if (!value.toObject().value(QLatin1String("kids")).toBool()) {
            main = value.toObject().value(QLatin1String("id")).toString();
        }
    }
    const QString film = titleId(QStringLiteral("Plain Film"), token);
    const QString odd = titleId(QStringLiteral("Odd Container"), token);
    const QString path = QStringLiteral("/api/v1/profiles/%1/watch-state").arg(main);
    const auto put = [&](const QString &id, qint64 position, const QDateTime &at) {
        const QJsonObject entry{{QStringLiteral("id"), id},
                                {QStringLiteral("position_ms"), position},
                                {QStringLiteral("duration_ms"), qint64{2 * 60 * 60 * 1000}},
                                {QStringLiteral("watched"), false},
                                {QStringLiteral("updated_at"), at.toString(Qt::ISODateWithMs)}};
        return request("PUT", path, token,
                       QJsonDocument(QJsonObject{{QStringLiteral("entries"), QJsonArray{entry}}}).toJson())
            .json();
    };
    const auto stored = [&](const QString &id) {
        for (const QJsonValue &entry :
             request("GET", path, token).json().value(QLatin1String("entries")).toArray()) {
            if (entry.toObject().value(QLatin1String("id")).toString() == id) {
                return entry.toObject();
            }
        }
        return QJsonObject();
    };
    const QDateTime earlier = QDateTime::currentDateTimeUtc().addSecs(-3600);
    QCOMPARE(put(film, 30 * 60 * 1000, earlier).value(QLatin1String("applied")).toArray().size(), 1);

    const QDateTime clearing = QDateTime::currentDateTimeUtc();
    {
        CatalogStore store(AppPaths::catalogFile());
        store.clearWatchHistory(main);
    }
    QCOMPARE(stored(film).value(QLatin1String("position_ms")).toInteger(), 0);

    // A phone that was offline sends what it had from before the clear.
    const QJsonObject late = put(film, 45 * 60 * 1000, earlier.addSecs(60));
    QCOMPARE(late.value(QLatin1String("entries")).toArray().at(0).toObject().value(QLatin1String("position_ms")).toInteger(), 0);
    QCOMPARE(stored(film).value(QLatin1String("position_ms")).toInteger(), 0);
    QCOMPARE(stored(film).value(QLatin1String("watched")).toBool(), false);

    // A title with no progress here at the clear: the phone's place in it
    // from before the clear is stored as the clear, not as 40 minutes.
    QVERIFY(stored(odd).isEmpty());
    const QJsonObject unseen = put(odd, 40 * 60 * 1000, earlier.addSecs(120));
    QCOMPARE(unseen.value(QLatin1String("applied")).toArray(), QJsonArray{odd});
    const QJsonObject cleared = stored(odd);
    QCOMPARE(cleared.value(QLatin1String("position_ms")).toInteger(), 0);
    QCOMPARE(cleared.value(QLatin1String("watched")).toBool(), false);
    QVERIFY(QDateTime::fromString(cleared.value(QLatin1String("updated_at")).toString(), Qt::ISODateWithMs)
            >= clearing);

    QTest::qWait(10);
    QCOMPARE(put(film, 50 * 60 * 1000, QDateTime::currentDateTimeUtc()).value(QLatin1String("applied")).toArray().size(), 1);
    QCOMPARE(stored(film).value(QLatin1String("position_ms")).toInteger(), 50 * 60 * 1000);
}

void TestMediaServer::anUnavailableRootKeepsItsTitlesButServesNothing()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString film = titleId(QStringLiteral("Plain Film"), token);
    const QString moved = m_dir.filePath(QStringLiteral("library/Movies-away"));
    QVERIFY(QDir().rename(m_movies, moved));
    QSignalSpy updated(m_server.get(), &MediaServer::libraryUpdated);
    m_server->rescan();
    QVERIFY(updated.wait(20'000));
    const QJsonArray titles = request("GET", QStringLiteral("/api/v1/catalog"), token).json().value(QLatin1String("titles")).toArray();
    bool kept = false;
    for (const QJsonValue &value : titles) {
        if (value.toObject().value(QLatin1String("id")).toString() == film) {
            kept = true;
            QCOMPARE(value.toObject().value(QLatin1String("available")).toBool(true), false);
        }
    }
    QVERIFY(kept);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1").arg(film), token).status, 503);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/artwork/%1/poster").arg(film), token).status, 503);
    QVERIFY(QDir().rename(moved, m_movies));
    m_server->rescan();
    QVERIFY(updated.wait(20'000));
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1").arg(film), token, {}, {{"Range", "bytes=0-0"}}).status, 206);
}

void TestMediaServer::hlsEncodersStopWhenTheClientGoesAway()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString odd = titleId(QStringLiteral("Odd Container"), token);
    const QJsonObject info = request("GET", QStringLiteral("/api/v1/stream/%1/info").arg(odd), token).json();
    QCOMPARE(info.value(QLatin1String("direct_play")).toBool(true), false);
    QCOMPARE(info.value(QLatin1String("hls")).toBool(), true);

    const QString ticket = request("POST", QStringLiteral("/api/v1/stream/%1/ticket").arg(odd), token).json().value(QLatin1String("ticket")).toString();
    const Reply master = request("GET", QStringLiteral("/api/v1/stream/%1/hls/master.m3u8?ticket=%2").arg(odd, ticket));
    QCOMPARE(master.status, 200);
    QVERIFY(master.body.startsWith("#EXTM3U"));
    const QString session = QString::fromLatin1(master.headers.value("x-marquee-hls-session"));
    QVERIFY(!session.isEmpty());
    const Reply playlist = request("GET", QStringLiteral("/api/v1/stream/%1/hls/%2/index.m3u8?ticket=%3").arg(odd, session, ticket));
    QCOMPARE(playlist.status, 200);
    // Segment lines carry the ticket, because a native player will not.
    QString segment;
    for (const QByteArray &line : playlist.body.split('\n')) {
        if (line.startsWith("seg")) {
            QVERIFY(line.contains("?ticket="));
            segment = QString::fromLatin1(line.left(line.indexOf('?')));
            break;
        }
    }
    QVERIFY(!segment.isEmpty());
    const Reply firstSegment = request("GET", QStringLiteral("/api/v1/stream/%1/hls/%2/%3?ticket=%4").arg(odd, session, segment, ticket));
    QCOMPARE(firstSegment.status, 200);
    QCOMPARE(firstSegment.headers.value("content-type"), QByteArray("video/mp2t"));
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1/hls/%2/..%2Findex.m3u8?ticket=%3").arg(odd, session, ticket)).status, 404);

    // Nobody asks for more: the reaper stops the encoder and removes its files.
    const QVector<qint64> running = m_server->tools().encoderProcessIds();
    QCOMPARE(running.size(), 1);
    const QString directory = QDir(AppPaths::cacheDirectory()).filePath(QStringLiteral("hls/") + session);
    QVERIFY(QFileInfo::exists(directory));
    QTRY_COMPARE_WITH_TIMEOUT(m_server->tools().sessionCount(), 0, 15'000);
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(directory), 10'000);
    QTRY_VERIFY_WITH_TIMEOUT(!processAlive(running.at(0)), 10'000);

    // A client that says it is done stops its encoder at once, and the
    // process is gone.
    const Reply again = request("GET", QStringLiteral("/api/v1/stream/%1/hls/master.m3u8?ticket=%2&start=10").arg(odd, ticket));
    QCOMPARE(again.status, 200);
    const QString second = QString::fromLatin1(again.headers.value("x-marquee-hls-session"));
    const QVector<qint64> pids = m_server->tools().encoderProcessIds();
    QCOMPARE(pids.size(), 1);
    QCOMPARE(request("DELETE", QStringLiteral("/api/v1/stream/%1/hls/%2?ticket=%3").arg(odd, second, ticket)).status, 200);
    QCOMPARE(m_server->tools().sessionCount(), 0);
    for (const qint64 pid : pids) {
        QTRY_VERIFY_WITH_TIMEOUT(!processAlive(pid), 10'000);
    }
}

void TestMediaServer::aFragmentedMp4KeepsTheFilmsTimeline()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString plain = titleId(QStringLiteral("Plain Film"), token);
    const QString odd = titleId(QStringLiteral("Odd Container"), token);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1/info").arg(odd), token).json().value(QLatin1String("fmp4")).toBool(), true);

    // A whole (short) film: H.264 copied, AAC, and the end of the body sent.
    const Reply whole = request("GET", QStringLiteral("/api/v1/stream/%1/fmp4").arg(plain), token);
    QCOMPARE(whole.status, 200);
    QCOMPARE(whole.headers.value("content-type"), QByteArray("video/mp4"));
    QCOMPARE(whole.headers.value("transfer-encoding"), QByteArray("chunked"));
    QCOMPARE(whole.body.mid(4, 4), QByteArray("ftyp"));
    const QString wholeFile = m_dir.filePath(QStringLiteral("whole.mp4"));
    QFile out(wholeFile);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(whole.body);
    out.close();
    const QHash<QString, double> wholeStarts = streamStarts(wholeFile);
    QVERIFY(wholeStarts.contains(QStringLiteral("video")) && wholeStarts.contains(QStringLiteral("audio")));
    QVERIFY(qAbs(wholeStarts.value(QStringLiteral("video"))) < 0.1);

    // Begun at 10 s, a re-encoded film sits at 10 s on the timeline: the
    // player needs no offset. Reading a little and hanging up ends the
    // encoder.
    QNetworkRequest partial(QUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/stream/%2/fmp4?start=10").arg(m_server->port()).arg(odd)));
    partial.setRawHeader("Authorization", "Bearer " + token);
    QNetworkReply *reply = m_network.get(partial);
    QByteArray head;
    QTRY_VERIFY_WITH_TIMEOUT((head += reply->readAll(), head.size() > 64 * 1024 || reply->isFinished()), 60'000);
    QCOMPARE(m_server->tools().streamCount(), 1);
    const QVector<qint64> pids = m_server->tools().encoderProcessIds();
    QCOMPARE(pids.size(), 1);
    reply->abort();
    reply->deleteLater();
    QTRY_COMPARE_WITH_TIMEOUT(m_server->tools().streamCount(), 0, 10'000);
    QTRY_VERIFY_WITH_TIMEOUT(!processAlive(pids.at(0)), 10'000);
    const QString partFile = m_dir.filePath(QStringLiteral("part.mp4"));
    QFile part(partFile);
    QVERIFY(part.open(QIODevice::WriteOnly));
    part.write(head);
    part.close();
    const QHash<QString, double> starts = streamStarts(partFile);
    QVERIFY2(qAbs(starts.value(QStringLiteral("video")) - 10.0) < 0.2,
             qPrintable(QStringLiteral("video starts at %1").arg(starts.value(QStringLiteral("video")))));

    // A ticket opens it too, and the Kids gate holds.
    const QString kidsToken = pair(QStringLiteral("kids"));
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1/fmp4").arg(odd), kidsToken.toLatin1()).status, 404);
}

void TestMediaServer::aClientThatStopsReadingHoldsItsEncoder()
{
#ifndef Q_OS_LINUX
    QSKIP("reads process states from /proc");
#endif
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString odd = titleId(QStringLiteral("Odd Container"), token);
    // A paused player stops reading: the server stops reading the encoder,
    // and once a few megabytes wait, holds it instead of buffering the film.
    auto socket = openUnread(QStringLiteral("/api/v1/stream/%1/fmp4").arg(odd), token);
    QVERIFY(socket);
    QTRY_COMPARE_WITH_TIMEOUT(m_server->tools().encoderProcessIds().size(), 1, 10'000);
    const qint64 pid = m_server->tools().encoderProcessIds().at(0);
    QTRY_COMPARE_WITH_TIMEOUT(processState(pid), 'T', 120'000);
    // Reading again lets it go on.
    QByteArray drained;
    QTRY_VERIFY_WITH_TIMEOUT((drained += socket->readAll(), processState(pid) != 'T'), 60'000);
    // Hanging up ends it, held or not.
    socket->abort();
    QTRY_COMPARE_WITH_TIMEOUT(m_server->tools().streamCount(), 0, 10'000);
    QTRY_VERIFY_WITH_TIMEOUT(!processAlive(pid), 10'000);
}

void TestMediaServer::stoppingTheServerStopsItsEncoders()
{
    const QByteArray token = pair(QStringLiteral("full")).toLatin1();
    const QString odd = titleId(QStringLiteral("Odd Container"), token);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/stream/%1/hls/master.m3u8").arg(odd), token).status, 200);
    const QVector<qint64> pids = m_server->tools().encoderProcessIds();
    QCOMPARE(pids.size(), 1);
    m_server.reset();
    for (const qint64 pid : pids) {
        // Reaped by Qt, so no zombie keeps the id alive either.
        QVERIFY2(!processAlive(pid), "an encoder outlived the server");
    }
    startServer();
}

void TestMediaServer::unpairingFromTheCommandLineEndsAccessOnARunningServer()
{
    // HLS sessions stay up unasked for the length of this test.
    m_server->tools().setIdleTimeoutMs(120'000);
    const QByteArray lost = pair(QStringLiteral("full")).toLatin1();
    const QByteArray kept = pair(QStringLiteral("full")).toLatin1();
    const QString lostId = request("GET", QStringLiteral("/api/v1/capabilities"), lost).json().value(QLatin1String("device_id")).toString();
    QVERIFY(!lostId.isEmpty());
    const QString odd = titleId(QStringLiteral("Odd Container"), kept);
    // The lost phone is streaming; the kept one has an HLS session.
    auto lostStream = openUnread(QStringLiteral("/api/v1/stream/%1/fmp4").arg(odd), lost);
    QVERIFY(lostStream);
    const Reply master = request("GET", QStringLiteral("/api/v1/stream/%1/hls/master.m3u8").arg(odd), kept);
    QCOMPARE(master.status, 200);
    const QString hlsDirectory = QDir(AppPaths::cacheDirectory()).filePath(
        QStringLiteral("hls/") + QString::fromLatin1(master.headers.value("x-marquee-hls-session")));
    QVERIFY(QFileInfo::exists(hlsDirectory));

    const QString runtime = m_dir.filePath(QStringLiteral("runtime-%1").arg(QTest::currentTestFunction()));
    const auto command = [runtime](const QStringList &arguments) {
        QProcess process;
        process.start(QStringLiteral(MARQUEE_SERVER_BINARY),
                      QStringList{QStringLiteral("--data-root"), runtime} + arguments);
        process.waitForFinished(30'000);
        return std::pair{process.exitCode(), QString::fromUtf8(process.readAllStandardOutput())};
    };
    const auto listed = command({QStringLiteral("--list-devices")});
    QCOMPARE(listed.first, 0);
    QVERIFY(listed.second.contains(lostId));
    const auto revoked = command({QStringLiteral("--revoke"), lostId});
    QCOMPARE(revoked.first, 0);
    QVERIFY(revoked.second.contains(QStringLiteral("Unpaired.")));

    // At once: the token is refused. Within seconds: its stream ends.
    QCOMPARE(request("GET", QStringLiteral("/api/v1/capabilities"), lost).status, 401);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/capabilities"), kept).status, 200);
    QTRY_VERIFY_WITH_TIMEOUT(!m_server->tools().activeDevices().contains(lostId), 15'000);
    QCOMPARE(m_server->tools().streamCount(), 0);
    // The device commands left the running server's stream cache alone.
    QVERIFY(QFileInfo::exists(hlsDirectory));
    QCOMPARE(m_server->tools().sessionCount(), 1);

    // A later pairing does not write the lost device back.
    const QByteArray third = pair(QStringLiteral("kids")).toLatin1();
    QVERIFY(!third.isEmpty());
    QVERIFY(!command({QStringLiteral("--list-devices")}).second.contains(lostId));

    // Nor does a restart bring it back.
    m_server.reset();
    startServer();
    QCOMPARE(request("GET", QStringLiteral("/api/v1/capabilities"), lost).status, 401);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/capabilities"), kept).status, 200);
    QCOMPARE(request("GET", QStringLiteral("/api/v1/capabilities"), third).status, 200);
}

void TestMediaServer::srtBecomesWebVtt()
{
    QCOMPARE(srtToWebVtt("1\r\n00:00:01,000 --> 00:00:02,000\r\nHi\r\n"),
             QByteArray("WEBVTT\n\n1\n00:00:01.000 --> 00:00:02.000\nHi\n"));
    QCOMPARE(srtToWebVtt("WEBVTT\n\nalready"), QByteArray("WEBVTT\n\nalready"));
}

QTEST_GUILESS_MAIN(TestMediaServer)

#include "tst_media_server.moc"
