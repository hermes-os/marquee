#include <QtTest>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QProcess>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrlQuery>

#include <algorithm>

#include "app/AppPaths.hpp"
#include "app/ApplicationController.hpp"
#include "catalog/LibraryRoot.hpp"
#include "navigation/NavigationController.hpp"
#include "playback/MpvVideoItem.hpp"
#include "playback/StreamAccess.hpp"
#include "profiles/ProfileStore.hpp"
#include "remote/CloudLibrary.hpp"
#include "MockMediaApi.hpp"

// The shipped shell with a media server beside its local folder: the
// server's titles reach every surface from the catalog, play as a stream
// with the token in a header only, keep their place when the server is
// gone, follow the Kids rule, and the Cloud Library comes and goes with the
// server and the profile.
namespace
{
const QString kServerId = QStringLiteral("7d0c2a51-3e94-4b8e-a6f2-5c19b0e4d873");

[[nodiscard]] bool writeJson(const QString &path, const QJsonObject &object)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly)
        && file.write(QJsonDocument(object).toJson()) > 0;
}

[[nodiscard]] bool writeFile(const QString &path)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("media") == 5;
}

/// The item named `objectName` in `item`'s visual tree. A Repeater's rows
/// are children of its parent item but not QObject children of anything,
/// so `findChild` cannot see them.
[[nodiscard]] QQuickItem *findIn(QQuickItem *item, const QString &objectName)
{
    if (item->objectName() == objectName) {
        return item;
    }
    for (QQuickItem *child : item->childItems()) {
        if (QQuickItem *found = findIn(child, objectName)) {
            return found;
        }
    }
    return nullptr;
}

struct Shell
{
    QTemporaryDir runtimeRoot;
    QTemporaryDir library;
    std::unique_ptr<ApplicationController> controller;
    std::unique_ptr<QQmlApplicationEngine> engine;
    QQuickWindow *window = nullptr;

    ~Shell()
    {
        engine.reset();
        controller.reset();
        stream_access::clear();
        AppPaths::clearRuntimeRoot();
    }

    [[nodiscard]] QQuickItem *find(const char *objectName) const
    {
        if (auto *item = window->findChild<QQuickItem *>(QString::fromLatin1(objectName))) {
            return item;
        }
        return findIn(window->contentItem(), QString::fromLatin1(objectName));
    }

    [[nodiscard]] bool hasTitle(const QString &mediaId) const
    {
        return controller->library()->itemForId(mediaId).has_value();
    }
};

// Saves a grab under $MARQUEE_REMOTE_SHOTS when set, so a display-backed run
// doubles as the visual check; the assertions never depend on it.
void snapshot(const Shell &shell, const char *name)
{
    const QString directory = qEnvironmentVariable("MARQUEE_REMOTE_SHOTS");
    if (directory.isEmpty()) {
        return;
    }
    QTest::qWait(400);
    QDir().mkpath(directory);
    shell.window->grabWindow().save(directory + QLatin1Char('/') + QLatin1String(name)
                                    + QLatin1String(".png"));
}

[[nodiscard]] bool rendersWithOpenGl(QQuickWindow *window)
{
    QSGRendererInterface *renderer = window->rendererInterface();
    return renderer != nullptr && renderer->graphicsApi() == QSGRendererInterface::OpenGL;
}

/// A few seconds of H.264 with a moving test card.
[[nodiscard]] bool writeClip(const QString &path)
{
    QProcess ffmpeg;
    ffmpeg.start(QStringLiteral("ffmpeg"),
                 {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"),
                  QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("testsrc2=s=640x360:r=24:d=6"), QStringLiteral("-c:v"),
                  QStringLiteral("libx264"), QStringLiteral("-preset"), QStringLiteral("ultrafast"),
                  QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
                  QStringLiteral("-movflags"), QStringLiteral("+faststart"), path});
    return ffmpeg.waitForFinished(120'000) && ffmpeg.exitStatus() == QProcess::NormalExit
        && ffmpeg.exitCode() == 0;
}

[[nodiscard]] QString idOf(const QString &remoteId)
{
    return remoteMediaId(kServerId, remoteId);
}

/// A watch-state entry as the server holds it.
[[nodiscard]] QJsonObject progressEntry(const QString &remoteId, qint64 positionMs,
                                        const QDateTime &at)
{
    return QJsonObject{{QStringLiteral("id"), remoteId},
                       {QStringLiteral("position_ms"), positionMs},
                       {QStringLiteral("duration_ms"), qint64{5'400'000}},
                       {QStringLiteral("watched"), false},
                       {QStringLiteral("updated_at"), at.toString(Qt::ISODateWithMs)}};
}
}

class RemoteShellTest final : public QObject
{
    Q_OBJECT

    /// Starts the app with one local film and the mock server, Den, switched
    /// on and paired unless `paired` is false, as a previous session left
    /// them in the config directory.
    [[nodiscard]] bool start(Shell &shell, MockMediaApi &api, bool paired = true)
    {
        const auto failed = [](const char *step) {
            qWarning("shell did not start: %s", step);
            return false;
        };
        AppPaths::setRuntimeRoot(shell.runtimeRoot.path());
        AppPaths::ensureDirectories();
        if (!writeFile(shell.library.path() + QStringLiteral("/Local Film (2001)/Local Film (2001).mkv"))
            || !writeJson(AppPaths::serversFile(),
                          QJsonObject{{QStringLiteral("servers"),
                                       QJsonArray{QJsonObject{{QStringLiteral("id"), kServerId},
                                                              {QStringLiteral("name"), QStringLiteral("Den")},
                                                              {QStringLiteral("url"), api.baseUrl()},
                                                              {QStringLiteral("enabled"), true}}}}})
            || !writeJson(AppPaths::serverTokensFile(),
                          paired ? QJsonObject{{kServerId, QString::fromUtf8(api.token)}}
                                 : QJsonObject{})) {
            return failed("fixture files");
        }
        shell.controller = std::make_unique<ApplicationController>();
        shell.controller->setStartFullscreen(false);
        shell.controller->setTemporaryLibraryRoot(shell.library.path());
        if (shell.controller->profiles()->rowCount() == 0) {
            (void)shell.controller->profiles()->addProfile(
                QStringLiteral("Main"), QStringLiteral("person.fill"), QStringLiteral("#4A90E2"),
                static_cast<int>(ProfileStore::Maturity::Adult));
        }
        const QString mainProfile =
            shell.controller->profiles()->profileAt(0).value(QStringLiteral("profileId")).toString();
        if (!choose(shell, mainProfile)) {
            return failed("choose profile");
        }
        shell.engine = std::make_unique<QQmlApplicationEngine>();
        shell.engine->rootContext()->setContextProperty(QStringLiteral("appController"),
                                                        shell.controller.get());
        shell.engine->loadFromModule(QStringLiteral("Marquee"), QStringLiteral("Main"));
        if (shell.engine->rootObjects().size() != 1) {
            return failed("load Main");
        }
        shell.window = qobject_cast<QQuickWindow *>(shell.engine->rootObjects().front());
        if (shell.window == nullptr) {
            return failed("window");
        }
        shell.window->resize(1600, 900);
        shell.window->requestActivate();
        shell.controller->navigation()->goHome();
        if (!QTest::qWaitForWindowExposed(shell.window)) {
            return failed("expose");
        }
        return true;
    }

    [[nodiscard]] static bool choose(Shell &shell, const QString &profileId)
    {
        if (!shell.controller->chooseProfile(profileId)) {
            qWarning("profile %s was not chosen", qPrintable(profileId));
            return false;
        }
        if (!QTest::qWaitFor([&] { return !shell.controller->profileExitInFlight(); })) {
            qWarning("profile %s is still being chosen", qPrintable(profileId));
            return false;
        }
        return true;
    }

    [[nodiscard]] static QStringList sidebarLabels(const Shell &shell)
    {
        QStringList labels;
        const QVariantList entries = shell.find("sidebar")->property("entries").toList();
        for (const QVariant &entry : entries) {
            labels.push_back(entry.toMap().value(QStringLiteral("label")).toString());
        }
        return labels;
    }

private slots:
    void remoteTitlesJoinTheLibraryAndPlayAsStreams()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998),
                                api.episode(QStringLiteral("e-1"), QStringLiteral("Lighthouse"), 1, 1,
                                            QStringLiteral("Beacon")),
                                api.episode(QStringLiteral("e-2"), QStringLiteral("Lighthouse"), 1, 2,
                                            QStringLiteral("Keeper"))};
        // An SRT and a WebVTT sidecar, as marquee-server lists them.
        api.subtitleTracks = {{QStringLiteral("en"), QStringLiteral("srt")},
                              {QStringLiteral("es"), QStringLiteral("vtt")}};
        Shell shell;
        QVERIFY(start(shell, api));

        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        QTRY_VERIFY(shell.controller->library()->rowCount() >= 2); // the local film too
        QTRY_VERIFY(shell.controller->shows()->episodeForId(idOf(QStringLiteral("e-1"))).has_value());
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));
        QVERIFY(!shell.controller->cloud()->available());
        QVERIFY(!sidebarLabels(shell).contains(QStringLiteral("Cloud Library")));
        snapshot(shell, "home-with-server");

        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
        const QUrl stream = shell.controller->player()->currentFileUrl();
        QCOMPARE(stream, QUrl(api.baseUrl() + QStringLiteral("/api/v1/stream/m-1")));
        QVERIFY(!stream.toString().contains(QString::fromUtf8(api.token)));
        const std::optional<stream_access::Access> access = stream_access::lookup(stream);
        QVERIFY(access);
        QCOMPARE(access->authorization, "Bearer " + api.token);
        // The subtitle list arrives without holding the player up, and each
        // track is asked for in a form the server delivers: marquee-server
        // has no `.srt` of a WebVTT file.
        QTRY_COMPARE(stream_access::lookup(stream)->subtitles.size(), 2);
        QCOMPARE(stream_access::lookup(stream)->subtitles.at(0).url,
                 QUrl(api.baseUrl() + QStringLiteral("/api/v1/subtitles/m-1/0.srt")));
        QCOMPARE(stream_access::lookup(stream)->subtitles.at(1).url,
                 QUrl(api.baseUrl() + QStringLiteral("/api/v1/subtitles/m-1/1.vtt")));
        QCOMPARE(shell.controller->player()->title(), QStringLiteral("Harbor Lights"));

        // The next episode of a remote show follows in place.
        shell.controller->playMediaId(idOf(QStringLiteral("e-1")));
        QVERIFY(shell.controller->hasNextEpisode());
        QVERIFY(shell.controller->playNextEpisode(idOf(QStringLiteral("e-1"))));
        QCOMPARE(shell.controller->player()->currentFileUrl(),
                 QUrl(api.baseUrl() + QStringLiteral("/api/v1/stream/e-2")));
        shell.controller->navigation()->goBack();
    }

    // The server goes away: the titles stay, Home says why they wait, a play
    // request is refused at once, and the progress made on them is kept.
    void anUnreachableServerKeepsItsTitles()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);

        const quint16 port = api.port();
        api.stop();
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(shell.controller->servers()->unreachableNames().contains(QStringLiteral("Den")),
                                 20'000);
        QVERIFY(shell.hasTitle(idOf(QStringLiteral("m-1"))));
        QTRY_VERIFY(shell.find("homeLibraryNotice") != nullptr
                    && shell.find("homeLibraryNotice")->isVisible());
        QVERIFY(shell.find("homeLibraryNotice")->property("text").toString().contains(QStringLiteral("Den")));
        snapshot(shell, "home-server-unreachable");

        QElapsedTimer clock;
        clock.start();
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QVERIFY(clock.elapsed() < 100);
        QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Media server unreachable"));
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);

        // It answers again: the notice goes and the title plays.
        QVERIFY(api.start(port));
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(shell.controller->servers()->unreachableNames().isEmpty(), 20'000);
        QTRY_VERIFY(!shell.find("homeLibraryNotice")->isVisible());
        shell.controller->dismissError();
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
    }

    // A server that answers with a redirect or a sign-in page (a tunnel's,
    // say), or refuses this device's token, is named on Home with what
    // Settings says of it, and Play says what to put right instead of
    // calling it away.
    void aServerThatAnswersWrongIsNamedOnHomeAndPlaySaysWhy_data()
    {
        QTest::addColumn<QString>("answer");
        QTest::newRow("redirect") << QStringLiteral("redirect");
        QTest::newRow("sign-in page") << QStringLiteral("page");
        QTest::newRow("401") << QStringLiteral("401");
    }

    void aServerThatAnswersWrongIsNamedOnHomeAndPlaySaysWhy()
    {
        QFETCH(QString, answer);
        const bool refuses = answer == QLatin1String("401");
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));

        const QByteArray token = api.token;
        if (refuses) {
            api.token = QByteArrayLiteral("mq_a_token_this_device_lacks_7d2e");
        } else if (answer == QLatin1String("redirect")) {
            api.intercept = [](const server::HttpRequest &) -> std::optional<server::HttpResponse> {
                server::HttpResponse response = server::HttpResponse::bytes(302, QByteArray(), "text/html");
                response.setHeader("Location", "https://sign-in.example.com/login");
                return response;
            };
        } else {
            api.intercept = [](const server::HttpRequest &) -> std::optional<server::HttpResponse> {
                return server::HttpResponse::bytes(
                    200, "<!doctype html><title>Sign in</title><p>Sign in to continue.</p>", "text/html");
            };
        }
        shell.controller->syncMediaServers();
        const QString expectedStatus = refuses ? QStringLiteral("unpaired") : QStringLiteral("error");
        QTRY_COMPARE_WITH_TIMEOUT(shell.controller->servers()->state(kServerId).status, expectedStatus, 20'000);
        const QString settingsSays = shell.controller->servers()->state(kServerId).statusText;
        QVERIFY2(settingsSays.contains(refuses                             ? QStringLiteral("Pair it again")
                                       : answer == QLatin1String("redirect") ? QStringLiteral("redirects elsewhere")
                                                                            : QStringLiteral("not as a media server")),
                 qPrintable(settingsSays));
        QVERIFY(shell.hasTitle(idOf(QStringLiteral("m-1"))));
        QVERIFY(shell.controller->servers()->unreachableNames().isEmpty());
        QTRY_VERIFY(shell.find("homeLibraryNotice") != nullptr
                    && shell.find("homeLibraryNotice")->isVisible());
        const QString notice = shell.find("homeLibraryNotice")->property("text").toString();
        QVERIFY2(notice.startsWith(QStringLiteral("A media server needs attention\nDen: ") + settingsSays),
                 qPrintable(notice));
        QVERIFY(!notice.contains(QStringLiteral("unreachable")));
        snapshot(shell, qPrintable(QStringLiteral("home-server-answers-") + answer));

        QElapsedTimer clock;
        clock.start();
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QVERIFY(clock.elapsed() < 100);
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
        if (refuses) {
            QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Media server not paired"));
            QCOMPARE(shell.controller->errorMessage(),
                     QStringLiteral("Den no longer accepts this device. Pair it again in Settings, under "
                                    "Media Servers, and Harbor Lights plays from where you left it."));
        } else {
            QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Media server error"));
            QCOMPARE(shell.controller->errorMessage(),
                     QStringLiteral("Den: ") + settingsSays
                         + QStringLiteral(" See it in Settings, under Media Servers. Harbor Lights plays "
                                          "once it connects again, from where you left it."));
        }

        // Put right, the notice goes and the title plays.
        shell.controller->dismissError();
        if (refuses) {
            api.token = token;
            shell.controller->servers()->setToken(kServerId, QString::fromUtf8(token));
        } else {
            api.intercept = nullptr;
            shell.controller->syncMediaServers();
        }
        QTRY_COMPARE_WITH_TIMEOUT(shell.controller->servers()->state(kServerId).status,
                                  QStringLiteral("online"), 20'000);
        QVERIFY(shell.controller->serversNeedingAttention().isEmpty());
        QTRY_VERIFY(!shell.find("homeLibraryNotice")->isVisible());
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
    }

    // A server that refused this device and then stops answering still
    // needs pairing: Home and Play say so, not that it plays when it
    // answers, which would only bring the refusal again.
    void aRefusedServerThatGoesAwayStillNeedsPairing()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        api.token = QByteArrayLiteral("mq_a_token_this_device_lacks_7d2e");
        shell.controller->syncMediaServers();
        QTRY_COMPARE_WITH_TIMEOUT(shell.controller->servers()->state(kServerId).status, QStringLiteral("unpaired"),
                                  20'000);

        api.stop();
        shell.controller->syncMediaServers();
        QTRY_COMPARE_WITH_TIMEOUT(shell.controller->servers()->state(kServerId).status,
                                  QStringLiteral("unreachable"), 20'000);
        QVERIFY(shell.controller->servers()->unreachableNames().isEmpty());
        QCOMPARE(shell.controller->serversNeedingAttention(),
                 QStringList{QStringLiteral("Den: The server no longer accepts this device. Pair it again.")});
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Media server not paired"));
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
    }

    // A server added but never paired has no titles to wait on, so Home
    // says nothing of it, whatever answers at its address.
    void aServerNeverPairedIsNotNamedOnHome()
    {
        MockMediaApi api;
        api.intercept = [](const server::HttpRequest &) -> std::optional<server::HttpResponse> {
            return server::HttpResponse::bytes(200, "<!doctype html><title>Router</title>", "text/html");
        };
        QVERIFY(api.start());
        Shell shell;
        QVERIFY(start(shell, api, false));
        // As Settings does when the server is added or tested.
        shell.controller->servers()->testConnection(kServerId);
        QTRY_COMPARE_WITH_TIMEOUT(shell.controller->servers()->state(kServerId).status, QStringLiteral("error"),
                                  20'000);
        QVERIFY(shell.controller->serversNeedingAttention().isEmpty());
        QVERIFY(shell.find("homeLibraryNotice") != nullptr);
        QVERIFY(!shell.find("homeLibraryNotice")->isVisible());
    }

    // A title on a drive the server cannot read stays listed, is refused at
    // once without asking the server for its stream, is never Play
    // Something's pick and never the next episode, and plays once the server
    // says the drive is back.
    void aTitleOnAnOfflineDriveIsListedButDoesNotPlay()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject away = api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998);
        away.insert(QStringLiteral("available"), false);
        QJsonObject awayEpisode =
            api.episode(QStringLiteral("e-2"), QStringLiteral("Lighthouse"), 1, 2, QStringLiteral("Keeper"));
        awayEpisode.insert(QStringLiteral("available"), false);
        api.titles = QJsonArray{away,
                                api.episode(QStringLiteral("e-1"), QStringLiteral("Lighthouse"), 1, 1,
                                            QStringLiteral("Beacon")),
                                awayEpisode};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        QTRY_VERIFY(shell.controller->shows()->episodeForId(idOf(QStringLiteral("e-2"))).has_value());
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));
        // Home says which server has a drive away, for as long as it is.
        QTRY_VERIFY(shell.find("homeLibraryNotice") != nullptr
                    && shell.find("homeLibraryNotice")->isVisible());
        const QString notice = shell.find("homeLibraryNotice")->property("text").toString();
        QVERIFY(notice.startsWith(QStringLiteral("A media server drive is offline\nDen\n")));
        snapshot(shell, "home-server-drive-offline");

        const QUrl awayStream(api.baseUrl() + QStringLiteral("/api/v1/stream/m-1"));
        const qsizetype catalogsBefore = api.requests(QStringLiteral("/api/v1/catalog")).size();
        QElapsedTimer clock;
        clock.start();
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QVERIFY(clock.elapsed() < 100);
        QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Title unavailable"));
        QVERIFY(shell.controller->errorMessage().contains(QStringLiteral("Harbor Lights")));
        QVERIFY(shell.controller->errorMessage().contains(QStringLiteral("Den")));
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
        // No stream was granted or handed to the player...
        QVERIFY(shell.controller->player()->currentFileUrl().isEmpty());
        QVERIFY(!stream_access::lookup(awayStream).has_value());
        // ...and a sync asks whether the drive is back.
        QTRY_VERIFY(api.requests(QStringLiteral("/api/v1/catalog")).size() > catalogsBefore);
        shell.controller->dismissError();

        // The episode after one that plays is on the drive that is away.
        shell.controller->playMediaId(idOf(QStringLiteral("e-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
        const QUrl playing = shell.controller->player()->currentFileUrl();
        QCOMPARE(playing, QUrl(api.baseUrl() + QStringLiteral("/api/v1/stream/e-1")));
        QVERIFY(!shell.controller->playNextEpisode(idOf(QStringLiteral("e-1"))));
        QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Title unavailable"));
        QCOMPARE(shell.controller->player()->mediaId(), idOf(QStringLiteral("e-1")));
        QCOMPARE(shell.controller->player()->currentFileUrl(), playing);
        shell.controller->dismissError();
        shell.controller->navigation()->goHome();
        QTRY_VERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);

        // Play Something passes it over even when it is the first pick.
        HomeRowsModel *rows = shell.controller->homeRows();
        QString salt;
        for (int index = 0; index < 200 && salt.isEmpty(); ++index) {
            const QString candidate = QStringLiteral("salt-%1").arg(index);
            rows->setPlaySomethingSaltForTest([candidate] { return candidate; });
            if (rows->playSomethingCandidates().value(0) == idOf(QStringLiteral("m-1"))) {
                salt = candidate;
            }
        }
        QVERIFY(!salt.isEmpty());
        shell.controller->playSomething();
        QTRY_COMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
        QVERIFY(shell.controller->player()->mediaId() != idOf(QStringLiteral("m-1")));
        shell.controller->navigation()->goHome();
        QTRY_VERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);

        // The player asks for a title's subtitles as it opens it, so none
        // asked for means neither was opened. (The stream requests are the
        // proof in a display-backed run; offscreen, libmpv loads nothing.)
        QTest::qWait(300);
        QVERIFY(api.requests(QStringLiteral("/api/v1/subtitles/m-1")).isEmpty());
        QVERIFY(api.requests(QStringLiteral("/api/v1/subtitles/e-2")).isEmpty());
        QVERIFY(api.requests(QStringLiteral("/api/v1/stream/m-1")).isEmpty());
        QVERIFY(api.requests(QStringLiteral("/api/v1/stream/e-2")).isEmpty());

        // The drive is back: the next sync's delta says so, the notice goes
        // and the film plays.
        away.insert(QStringLiteral("available"), true);
        api.titles.replace(0, away);
        awayEpisode.insert(QStringLiteral("available"), true);
        api.titles.replace(2, awayEpisode);
        ++api.cursor;
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(
            shell.controller->library()->itemForId(idOf(QStringLiteral("m-1")))->remoteAvailable, 20'000);
        QTRY_VERIFY(!shell.find("homeLibraryNotice")->isVisible());
        QVERIFY(shell.controller->serversWithOfflineDrives().isEmpty());
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
        QCOMPARE(shell.controller->player()->currentFileUrl(),
                 QUrl(api.baseUrl() + QStringLiteral("/api/v1/stream/m-1")));
        shell.controller->navigation()->goBack();
    }

    // Clearing watch history clears the server's copy too: what this
    // machine had and what a phone left on the server since this machine's
    // last sync both go to zero there, a later sync brings neither back, and
    // progress made after the clear syncs as before. A new token that
    // matches the profile to another one there keeps that profile's history
    // of titles this machine had none of; a title this machine cleared is
    // cleared there too, by its newer zero row, as newer progress would be.
    void clearingWatchHistoryClearsTheServersCopy()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Night Ferry"), 2003),
                                api.movie(QStringLiteral("m-3"), QStringLiteral("Salt Road"), 2011)};
        const QDateTime earlier = QDateTime::currentDateTimeUtc().addSecs(-3600);
        const QString serverProfile = QStringLiteral("srv-main");
        const auto onServer = [&api, &serverProfile](const QString &remoteId) {
            return api.watch.value(serverProfile).value(remoteId);
        };
        api.watch[serverProfile].insert(QStringLiteral("m-1"),
                                        progressEntry(QStringLiteral("m-1"), 1'200'000, earlier));
        Shell shell;
        QVERIFY(start(shell, api));
        const auto resumeOf = [&shell](const QString &remoteId) {
            const std::optional<MediaItem> item = shell.controller->library()->itemForId(idOf(remoteId));
            return item ? item->resumePositionMs : qint64{-1};
        };
        QTRY_COMPARE_WITH_TIMEOUT(resumeOf(QStringLiteral("m-1")), qint64{1'200'000}, 20'000);
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));
        api.watch[serverProfile].insert(
            QStringLiteral("m-2"), progressEntry(QStringLiteral("m-2"), 900'000, earlier.addSecs(60)));

        QSignalSpy cleared(shell.controller.get(), &ApplicationController::watchHistoryCleared);
        shell.controller->clearWatchHistory();
        QTRY_COMPARE(cleared.count(), 1);
        QTRY_COMPARE(resumeOf(QStringLiteral("m-1")), qint64{0});
        QTRY_COMPARE_WITH_TIMEOUT(onServer(QStringLiteral("m-1")).value(QStringLiteral("position_ms")).toInteger(),
                                  0, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(onServer(QStringLiteral("m-2")).value(QStringLiteral("position_ms")).toInteger(),
                                  0, 20'000);
        QVERIFY(!onServer(QStringLiteral("m-1")).value(QStringLiteral("watched")).toBool());

        // Progress a phone makes after the clear arrives as before, and the
        // reload that shows it shows m-1 still cleared: the sync brought
        // nothing back.
        api.watch[serverProfile].insert(
            QStringLiteral("m-2"),
            progressEntry(QStringLiteral("m-2"), 1'500'000, QDateTime::currentDateTimeUtc()));
        shell.controller->syncMediaServers();
        QTRY_COMPARE_WITH_TIMEOUT(resumeOf(QStringLiteral("m-2")), qint64{1'500'000}, 20'000);
        QCOMPARE(resumeOf(QStringLiteral("m-1")), qint64{0});
        QCOMPARE(onServer(QStringLiteral("m-1")).value(QStringLiteral("position_ms")).toInteger(), 0);

        // Paired again, and the new token matches Main to another profile
        // there, with history from before the clear. The whole catalog comes
        // again with the new token.
        const QString otherProfile = QStringLiteral("srv-main-2");
        const auto onOther = [&api, &otherProfile](const QString &remoteId) {
            return api.watch.value(otherProfile).value(remoteId).value(QStringLiteral("position_ms")).toInteger();
        };
        api.profiles = QJsonArray{QJsonObject{{QStringLiteral("id"), otherProfile},
                                              {QStringLiteral("name"), QStringLiteral("Main")},
                                              {QStringLiteral("maturity"), QStringLiteral("adult")},
                                              {QStringLiteral("maturity_level"), 3}}};
        api.watch[otherProfile].insert(QStringLiteral("m-1"),
                                       progressEntry(QStringLiteral("m-1"), 3'000'000, earlier));
        api.watch[otherProfile].insert(QStringLiteral("m-3"),
                                       progressEntry(QStringLiteral("m-3"), 2'400'000, earlier));
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        api.log.clear();
        shell.controller->servers()->setToken(kServerId, QString::fromUtf8(api.token));
        // m-3, which this machine had no progress on, keeps its place there
        // and arrives here; m-1, which it cleared, is cleared there too.
        QTRY_COMPARE_WITH_TIMEOUT(resumeOf(QStringLiteral("m-3")), qint64{2'400'000}, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(onOther(QStringLiteral("m-1")), 0, 20'000);
        QCOMPARE(onOther(QStringLiteral("m-3")), 2'400'000);
        QCOMPARE(resumeOf(QStringLiteral("m-1")), qint64{0});
        const QList<MockMediaApi::Logged> catalogs = api.requests(QStringLiteral("/api/v1/catalog"));
        QVERIFY(!catalogs.isEmpty());
        QVERIFY(catalogs.first().query.isEmpty());
    }

    // A server that is away when the history is cleared is cleared when it
    // answers again, with what a phone left there that this machine never
    // saw.
    void aServerAwayAtTheClearIsClearedWhenItAnswers()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        const quint16 port = api.port();
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Night Ferry"), 2003)};
        const QDateTime earlier = QDateTime::currentDateTimeUtc().addSecs(-3600);
        const QString serverProfile = QStringLiteral("srv-main");
        const auto onServer = [&api, &serverProfile](const QString &remoteId) {
            return api.watch.value(serverProfile).value(remoteId);
        };
        api.watch[serverProfile].insert(QStringLiteral("m-1"),
                                        progressEntry(QStringLiteral("m-1"), 1'200'000, earlier));
        Shell shell;
        QVERIFY(start(shell, api));
        const auto resumeOf = [&shell](const QString &remoteId) {
            const std::optional<MediaItem> item = shell.controller->library()->itemForId(idOf(remoteId));
            return item ? item->resumePositionMs : qint64{-1};
        };
        QTRY_COMPARE_WITH_TIMEOUT(resumeOf(QStringLiteral("m-1")), qint64{1'200'000}, 20'000);

        api.stop();
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(
            shell.controller->servers()->unreachableNames().contains(QStringLiteral("Den")), 20'000);
        api.watch[serverProfile].insert(
            QStringLiteral("m-2"), progressEntry(QStringLiteral("m-2"), 900'000, earlier.addSecs(60)));
        shell.controller->clearWatchHistory();
        QTRY_COMPARE(resumeOf(QStringLiteral("m-1")), qint64{0});

        QVERIFY(api.start(port));
        shell.controller->syncMediaServers();
        QTRY_COMPARE_WITH_TIMEOUT(onServer(QStringLiteral("m-1")).value(QStringLiteral("position_ms")).toInteger(),
                                  0, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(onServer(QStringLiteral("m-2")).value(QStringLiteral("position_ms")).toInteger(),
                                  0, 20'000);
        QTRY_VERIFY(shell.controller->servers()->unreachableNames().isEmpty());
    }

    // A server paired while it is switched off is paired at a clear made
    // before it is switched on, so the clear reaches it then, with what a
    // phone left there that this machine never saw.
    void aServerPairedWhileSwitchedOffIsClearedWhenSwitchedOn()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        const QString serverProfile = QStringLiteral("srv-main");
        api.watch[serverProfile].insert(
            QStringLiteral("m-1"),
            progressEntry(QStringLiteral("m-1"), 1'200'000, QDateTime::currentDateTimeUtc().addSecs(-3600)));
        Shell shell;
        QVERIFY(start(shell, api, false));
        RemoteServers *servers = shell.controller->servers();
        // The app has read its library: the local film is listed.
        QTRY_VERIFY_WITH_TIMEOUT(shell.controller->library()->rowCount() > 0, 20'000);
        servers->setEnabled(kServerId, false);
        servers->setToken(kServerId, QString::fromUtf8(api.token));
        QTRY_COMPARE(servers->state(kServerId).status, QStringLiteral("disabled"));
        QVERIFY(api.requests(QStringLiteral("/api/v1/catalog")).isEmpty());

        QSignalSpy cleared(shell.controller.get(), &ApplicationController::watchHistoryCleared);
        shell.controller->clearWatchHistory();
        QVERIFY(cleared.wait());
        servers->setEnabled(kServerId, true);
        QTRY_COMPARE_WITH_TIMEOUT(api.watch.value(serverProfile)
                                      .value(QStringLiteral("m-1"))
                                      .value(QStringLiteral("position_ms"))
                                      .toInteger(),
                                  0, 20'000);
        // Listed here as cleared too, once the library is read again.
        QTRY_COMPARE_WITH_TIMEOUT(
            [&shell] {
                const std::optional<MediaItem> film =
                    shell.controller->library()->itemForId(idOf(QStringLiteral("m-1")));
                return film ? film->resumePositionMs : qint64{-1};
            }(),
            qint64{0}, 20'000);
    }

    // Switching a server off stops the sync under way. Paired again while off
    // and covered by a clear, it gets the clear under its new token when it
    // is switched on, with what a phone left there after the clear.
    void aServerSwitchedOffMidSyncIsClearedUnderItsNewToken()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998),
                                api.movie(QStringLiteral("m-2"), QStringLiteral("Night Ferry"), 2003)};
        const QString serverProfile = QStringLiteral("srv-main");
        const auto anHourAgo = [](const QString &remoteId, qint64 positionMs) {
            return progressEntry(remoteId, positionMs, QDateTime::currentDateTimeUtc().addSecs(-3600));
        };
        const auto onServer = [&api, &serverProfile](const QString &remoteId) {
            return api.watch.value(serverProfile).value(remoteId).value(QStringLiteral("position_ms")).toInteger();
        };
        const auto here = [](Shell &shell, const QString &remoteId) {
            const std::optional<MediaItem> film = shell.controller->library()->itemForId(idOf(remoteId));
            return film ? film->resumePositionMs : qint64{-1};
        };
        api.watch[serverProfile].insert(QStringLiteral("m-1"), anHourAgo(QStringLiteral("m-1"), 1'200'000));
        // The first sync waits on its catalog.
        api.hold = [](const server::HttpRequest &request) {
            return request.path == QLatin1String("/api/v1/catalog");
        };
        Shell shell;
        QVERIFY(start(shell, api));
        RemoteServers *servers = shell.controller->servers();
        QTRY_COMPARE_WITH_TIMEOUT(api.heldCount(), 1, 20'000);

        // Switched off and paired again: the server still accepts the first
        // token.
        servers->setEnabled(kServerId, false);
        api.formerTokens = {api.token};
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        servers->setToken(kServerId, QString::fromUtf8(api.token));
        QTRY_COMPARE(servers->state(kServerId).status, QStringLiteral("disabled"));
        QSignalSpy cleared(shell.controller.get(), &ApplicationController::watchHistoryCleared);
        shell.controller->clearWatchHistory();
        QVERIFY(cleared.wait());

        // The first sync gets its catalog now, and nothing follows it.
        api.hold = {};
        api.log.clear();
        api.answerHeld();
        QTest::qWait(500);
        QCOMPARE(api.log.size(), 1);
        // A phone that was away sends progress from before the clear.
        api.watch[serverProfile].insert(QStringLiteral("m-2"), anHourAgo(QStringLiteral("m-2"), 900'000));

        servers->setEnabled(kServerId, true);
        QTRY_COMPARE_WITH_TIMEOUT(onServer(QStringLiteral("m-1")), 0, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(onServer(QStringLiteral("m-2")), 0, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(here(shell, QStringLiteral("m-1")), qint64{0}, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(here(shell, QStringLiteral("m-2")), qint64{0}, 20'000);
        // The new pairing was given the whole catalog.
        const QList<MockMediaApi::Logged> catalogs = api.requests(QStringLiteral("/api/v1/catalog"));
        QVERIFY(catalogs.size() >= 2);
        QCOMPARE(catalogs.at(1).authorization, "Bearer " + api.token);
        QVERIFY(catalogs.at(1).query.isEmpty());
    }

    // The server found a drive gone after this machine's last sync: it
    // refuses the title's subtitle list the way it refuses its stream, so
    // the player closes with the same notice, and the sync that follows
    // marks the title, so the next Play is refused at once.
    void aDriveLostSinceTheLastSyncClosesThePlayerWithTheNotice()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonObject film = api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998);
        api.titles = QJsonArray{film};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));

        film.insert(QStringLiteral("available"), false);
        api.titles.replace(0, film);
        ++api.cursor;
        api.intercept = [](const server::HttpRequest &request) -> std::optional<server::HttpResponse> {
            if (request.path.startsWith(QLatin1String("/api/v1/subtitles/"))
                || request.path.startsWith(QLatin1String("/api/v1/stream/"))) {
                return server::HttpResponse::json(
                    503, QByteArrayLiteral(R"({"error":"source_unavailable","message":"offline"})"));
            }
            return std::nullopt;
        };
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
        QTRY_VERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
        QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Title unavailable"));
        QVERIFY(shell.controller->errorMessage().contains(QStringLiteral("Harbor Lights")));
        QTRY_VERIFY_WITH_TIMEOUT(
            !shell.controller->library()->itemForId(idOf(QStringLiteral("m-1")))->remoteAvailable, 20'000);
        shell.controller->dismissError();

        const qsizetype subtitlesAsked = api.requests(QStringLiteral("/api/v1/subtitles/m-1")).size();
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->errorTitle(), QStringLiteral("Title unavailable"));
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
        QTest::qWait(300);
        QCOMPARE(api.requests(QStringLiteral("/api/v1/subtitles/m-1")).size(), subtitlesAsked);
    }

    // Play Something takes the first title it can open. A server's title is
    // judged without touching a disk, so titles on a drive that is away do
    // not use up the few tries a local library gets, however many come
    // first. With nothing it can open, it plays nothing and says nothing.
    void playSomethingPassesOverEveryServerTitleItCannotOpen()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        QJsonArray titles;
        for (int index = 1; index <= 7; ++index) {
            QJsonObject film = api.movie(QStringLiteral("m-%1").arg(index),
                                         QStringLiteral("Away %1").arg(index), 1990 + index);
            film.insert(QStringLiteral("available"), false);
            titles.append(film);
        }
        api.titles = titles;
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-7"))), 20'000);
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));

        HomeRowsModel *rows = shell.controller->homeRows();
        QString local;
        for (const QString &id : rows->playSomethingCandidates()) {
            if (!id.startsWith(QLatin1String("r:"))) {
                local = id;
            }
        }
        QVERIFY(!local.isEmpty());
        QString salt;
        for (int index = 0; index < 500 && salt.isEmpty(); ++index) {
            const QString candidate = QStringLiteral("salt-%1").arg(index);
            rows->setPlaySomethingSaltForTest([candidate] { return candidate; });
            if (rows->playSomethingCandidates().indexOf(local) >= 5) {
                salt = candidate;
            }
        }
        QVERIFY(!salt.isEmpty());
        shell.controller->playSomething();
        QTRY_COMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
        QCOMPARE(shell.controller->player()->mediaId(), local);
        shell.controller->navigation()->goHome();
        QTRY_VERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);

        QVERIFY(QFile::remove(shell.library.path()
                              + QStringLiteral("/Local Film (2001)/Local Film (2001).mkv")));
        shell.controller->dismissError();
        shell.controller->playSomething();
        QTest::qWait(300);
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
        QVERIFY(!shell.controller->hasError());
        QVERIFY(api.requests(QStringLiteral("/api/v1/subtitles/m-1")).isEmpty());
    }

    // A Tape Machine says only of its whole library that it cannot read it,
    // and a delta in which no title changed lists none: the flag alone takes
    // every title of it out of play and brings them back, here and on Home.
    void aTapeMachineLibraryThatGoesAndComesBackChangesWhatPlays()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        QTRY_COMPARE(shell.controller->servers()->state(kServerId).status, QStringLiteral("online"));
        const auto playable = [&shell] {
            return shell.controller->library()->itemForId(idOf(QStringLiteral("m-1")))->remoteAvailable;
        };
        QVERIFY(playable());
        const auto onlyDeltas = [&api](int cursor) {
            const QList<MockMediaApi::Logged> asked = api.requests(QStringLiteral("/api/v1/catalog"));
            return !asked.isEmpty()
                && std::all_of(asked.cbegin(), asked.cend(), [cursor](const MockMediaApi::Logged &request) {
                       return request.query == QStringLiteral("cursor=%1").arg(cursor);
                   });
        };

        api.deltaTitles = QJsonArray{};
        api.log.clear();
        api.libraryAvailable = false;
        ++api.cursor;
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(!playable(), 20'000);
        QVERIFY(onlyDeltas(api.cursor - 1));
        QTRY_COMPARE(shell.controller->serversWithOfflineDrives(), QStringList{QStringLiteral("Den")});
        QTRY_VERIFY(shell.find("homeLibraryNotice")->isVisible());

        api.log.clear();
        api.libraryAvailable = true;
        ++api.cursor;
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(playable(), 20'000);
        QVERIFY(onlyDeltas(api.cursor - 1));
        QTRY_VERIFY(shell.controller->serversWithOfflineDrives().isEmpty());
        QTRY_VERIFY(!shell.find("homeLibraryNotice")->isVisible());
        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QCOMPARE(shell.controller->navigation()->route(), NavigationController::Route::Player);
    }

    // Home's notice gives each kind of trouble its own heading and advice, so
    // a server whose drive is offline is never listed as unreachable, nor as
    // a missing folder.
    void theNoticeGivesEachKindOfTroubleItsOwnHeading()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        Shell shell;
        QVERIFY(start(shell, api));
        QQmlComponent component(shell.engine.get());
        component.setData(QByteArrayLiteral("import QtQuick\nimport Marquee\n"
                                            "LibraryNotice {\n"
                                            "    roots: [\"/home/alex/Videos/Movies\"]\n"
                                            "    servers: [\"Attic\"]\n"
                                            "    drives: [\"Den\", \"Loft\", \"Porch\", \"Shed\"]\n"
                                            "    attention: [\"Porch: The server no longer accepts this "
                                            "device. Pair it again.\"]\n"
                                            "}\n"),
                          QUrl(QStringLiteral("qrc:/library-notice-probe.qml")));
        QVERIFY2(!component.isError(), qPrintable(component.errorString()));
        const std::unique_ptr<QObject> notice(component.create());
        QVERIFY(notice != nullptr);
        const QStringList expected{
            QStringLiteral("Library folder not available"),
            QStringLiteral("/home/alex/Videos/Movies"),
            QStringLiteral("Plug the drive in and rescan in Settings, or change the library folders in Settings."),
            QStringLiteral("Media server unreachable"),
            QStringLiteral("Attic"),
            QStringLiteral("Its titles and your progress are kept, and play again when it answers. "
                           "Check the server or the network in Settings."),
            QStringLiteral("4 media servers have a drive offline"),
            QStringLiteral("Den"),
            QStringLiteral("Loft"),
            QStringLiteral("Porch"),
            QStringLiteral("and 1 more"),
            QStringLiteral("The titles on those drives and your progress are kept, and play again once the "
                           "servers can read them."),
            QStringLiteral("A media server needs attention"),
            QStringLiteral("Porch: The server no longer accepts this device. Pair it again."),
            QStringLiteral("Its titles and your progress are kept, and play again once it connects. "
                           "See it in Settings, under Media Servers.")};
        QCOMPARE(notice->property("text").toString().split(QLatin1Char('\n')), expected);
        // A folder's path keeps both ends; a server's line says what is
        // wrong, so it wraps and keeps all of it.
        QQuickItem *noticeItem = qobject_cast<QQuickItem *>(notice.get());
        QVERIFY(noticeItem != nullptr);
        const auto lineNamed = [&](const QString &text) -> QQuickItem * {
            QList<QQuickItem *> pending = noticeItem->childItems();
            while (!pending.isEmpty()) {
                QQuickItem *item = pending.takeFirst();
                if (item->objectName() == QLatin1String("libraryNoticePath")
                    && item->property("text").toString() == text) {
                    return item;
                }
                pending.append(item->childItems());
            }
            return nullptr;
        };
        QQuickItem *pathLine = lineNamed(QStringLiteral("/home/alex/Videos/Movies"));
        QQuickItem *serverLine =
            lineNamed(QStringLiteral("Porch: The server no longer accepts this device. Pair it again."));
        QVERIFY(pathLine != nullptr && serverLine != nullptr);
        QCOMPARE(pathLine->property("wrapMode").toInt(), 0);   // Text.NoWrap
        QCOMPARE(pathLine->property("elide").toInt(), 2);      // Text.ElideMiddle
        QCOMPARE(serverLine->property("wrapMode").toInt(), 4); // Text.Wrap
        QCOMPARE(serverLine->property("elide").toInt(), 3);    // Text.ElideNone

        // One kind alone reads as it always has.
        notice->setProperty("roots", QStringList());
        notice->setProperty("drives", QStringList());
        notice->setProperty("attention", QStringList());
        QCOMPARE(notice->property("text").toString(),
                 QStringLiteral("Media server unreachable\nAttic\nIts titles and your progress are kept, and "
                                "play again when it answers. Check the server or the network in Settings."));
    }

    // A Kids profile sees only what both the server and the local rule allow,
    // and no Cloud Library; a grown-up profile on a Tape Machine gets it.
    void kidsGateAndCloudLibrary()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        api.cloudLibrary = true;
        QVERIFY(api.start());
        api.titles = QJsonArray{
            api.movie(QStringLiteral("m-adult"), QStringLiteral("Toy Parade"), 2004,
                      QStringLiteral("adult"), QStringLiteral("G")),
            api.movie(QStringLiteral("m-kids"), QStringLiteral("Puppet Days"), 2005,
                      QStringLiteral("kids"), QStringLiteral("G"))};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-adult"))), 20'000);
        QTRY_VERIFY(shell.controller->cloud()->available());
        QTRY_VERIFY(sidebarLabels(shell).contains(QStringLiteral("Cloud Library")));
        api.searchResults = QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("Night of the Comet")},
                        {QStringLiteral("detail"), QStringLiteral("1984 · 1080p")},
                        {QStringLiteral("size_bytes"), 2'400'000'000LL},
                        {QStringLiteral("request"),
                         QJsonObject{{QStringLiteral("kind"), QStringLiteral("movie")},
                                     {QStringLiteral("title"), QStringLiteral("Night of the Comet")},
                                     {QStringLiteral("year"), 1984}}}}};
        api.jobs = QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("job-1")},
                                          {QStringLiteral("title"), QStringLiteral("Harbor Lights")},
                                          {QStringLiteral("state"), QStringLiteral("acquiring")},
                                          {QStringLiteral("active"), true},
                                          {QStringLiteral("progress"), 0.42}}};
        shell.controller->navigation()->openRoute(NavigationController::Route::Cloud);
        QTRY_VERIFY(shell.find("cloudTitle") != nullptr);
        shell.controller->cloud()->search(QStringLiteral("comet"));
        QTRY_COMPARE(shell.controller->cloud()->results().size(), 1);
        QTRY_COMPARE(shell.controller->cloud()->jobs().size(), 1);
        snapshot(shell, "cloud-library");

        const QString kids = shell.controller->profiles()->addProfile(
            QStringLiteral("Kid"), QStringLiteral("star.fill"), QStringLiteral("#F5A623"),
            static_cast<int>(ProfileStore::Maturity::Kids));
        QVERIFY2(!kids.isEmpty(), qPrintable(QString::number(shell.controller->profiles()->rowCount())));
        QVERIFY2(!shell.controller->profileExitInFlight(), "exit in flight");
        QVERIFY(choose(shell, kids));
        QVERIFY(shell.controller->kidsMode());
        QVERIFY(!shell.controller->cloud()->available());
        QTRY_VERIFY(!sidebarLabels(shell).contains(QStringLiteral("Cloud Library")));
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Cloud);
        QVERIFY(shell.find("cloudTitle") == nullptr);
        QTRY_VERIFY(shell.hasTitle(idOf(QStringLiteral("m-kids"))));
        QVERIFY(!shell.hasTitle(idOf(QStringLiteral("m-adult"))));
        snapshot(shell, "kids-home-no-cloud");
        shell.controller->dismissError();
        shell.controller->playMediaId(idOf(QStringLiteral("m-adult")));
        QCOMPARE(shell.controller->errorMessage(),
                 QStringLiteral("This title is not available on this profile."));
        QVERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
    }

    // On the Cloud screen a show opens to its seasons by remote: Select on
    // the show lists season 1's packs, Right steps the season, Select on a
    // pack queues a tv job, and Back closes the show before it leaves.
    void aShowOpensToItsSeasonsByRemote()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        api.cloudLibrary = true;
        api.shows = QJsonArray{MockMediaApi::tmdbShow(QStringLiteral("Gunsmoke"), 1851, 1955)};
        api.seasonPacks = QStringList{QStringLiteral("Gunsmoke S01 1080p"),
                                      QStringLiteral("Gunsmoke S01 720p")};
        QVERIFY(api.start());
        Shell shell;
        QVERIFY(start(shell, api));
        CloudLibrary *cloud = shell.controller->cloud();
        QTRY_VERIFY_WITH_TIMEOUT(cloud->available(), 20'000);
        cloud->setIntervalsForTest(50, 100, 50);
        shell.controller->navigation()->openRoute(NavigationController::Route::Cloud);
        QQuickItem *screen = nullptr;
        QTRY_VERIFY((screen = shell.find("cloudScroller")) != nullptr);
        screen = screen->parentItem();
        // The sidebar holds the remote on arrival; Right hands it over.
        QTest::keyClick(shell.window, Qt::Key_Right);
        QTRY_VERIFY(screen->hasActiveFocus());

        cloud->setSearchKind(QStringLiteral("show"));
        cloud->search(QStringLiteral("Gunsmoke"));
        QTRY_COMPARE(cloud->results().size(), 1);
        for (int step = 0; step < 10 && screen->property("zone").toString() != QLatin1String("results");
             ++step) {
            QTest::keyClick(shell.window, Qt::Key_Down);
        }
        QCOMPARE(screen->property("zone").toString(), QStringLiteral("results"));
        QTRY_VERIFY(shell.find("cloudResultAction") != nullptr
                    && shell.find("cloudResultAction")->property("text").toString()
                        == QStringLiteral("Seasons \u203A"));

        QTest::keyClick(shell.window, Qt::Key_Return);
        QCOMPARE(cloud->showTitle(), QStringLiteral("Gunsmoke"));
        QCOMPARE(screen->property("zone").toString(), QStringLiteral("season"));
        QTRY_COMPARE(cloud->results().size(), 2);
        QVERIFY(shell.find("cloudSeason")->isVisible());
        QCOMPARE(shell.find("cloudSeasonLabel")->property("text").toString(), QStringLiteral("Season 1"));
        snapshot(shell, "cloud-show-seasons");

        QTest::keyClick(shell.window, Qt::Key_Right);
        QCOMPARE(cloud->season(), 2);
        QTRY_COMPARE(cloud->results().size(), 2);
        QCOMPARE(QUrlQuery(api.requests(QStringLiteral("/api/v1/cloud/search")).constLast().query)
                     .queryItemValue(QStringLiteral("season")),
                 QStringLiteral("2"));

        QTest::keyClick(shell.window, Qt::Key_Down);
        QCOMPARE(screen->property("zone").toString(), QStringLiteral("results"));
        QTest::keyClick(shell.window, Qt::Key_Return);
        QTRY_COMPARE(api.requests(QStringLiteral("/api/v1/cloud/requests")).size(), 1);
        const QJsonObject sent = QJsonDocument::fromJson(
            api.requests(QStringLiteral("/api/v1/cloud/requests")).first().body).object();
        QCOMPARE(sent.value(QStringLiteral("kind")).toString(), QStringLiteral("tv"));
        QCOMPARE(sent.value(QStringLiteral("season")).toInt(), 2);
        QTRY_COMPARE(cloud->jobs().size(), 1);

        // Back closes the show first, then leaves for the sidebar.
        QTest::keyClick(shell.window, Qt::Key_Escape);
        QVERIFY(cloud->showTitle().isEmpty());
        QCOMPARE(cloud->results().size(), 1);
        QCOMPARE(screen->property("zone").toString(), QStringLiteral("results"));
        QVERIFY(screen->hasActiveFocus());
        QTest::keyClick(shell.window, Qt::Key_Escape);
        QTRY_VERIFY(!screen->hasActiveFocus());
    }

    // The remote stays on the route it was on while the sidebar's list gains
    // and loses the Cloud Library row: the server going away and coming back
    // recomposes the list under the focus.
    void sidebarFocusSurvivesTheRecomposedList()
    {
        MockMediaApi api;
        api.tapeMachine = true;
        api.cloudLibrary = true;
        QVERIFY(api.start());
        Shell shell;
        QVERIFY(start(shell, api));
        QQuickItem *sidebar = shell.find("sidebar");
        QVERIFY(sidebar != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(sidebarLabels(shell).contains(QStringLiteral("Cloud Library")), 20'000);
        const QStringList withCloud = sidebarLabels(shell);
        sidebar->setProperty("focusedIndex", withCloud.indexOf(QStringLiteral("Settings")));

        const quint16 port = api.port();
        api.stop();
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(!sidebarLabels(shell).contains(QStringLiteral("Cloud Library")), 20'000);
        QCOMPARE(sidebarLabels(shell).at(sidebar->property("focusedIndex").toInt()),
                 QStringLiteral("Settings"));

        // Play Something sits below the routes; it stays focused as the row
        // above it comes back.
        sidebar->setProperty("focusedIndex", sidebar->property("playSomethingIndex"));
        QVERIFY(api.start(port));
        shell.controller->syncMediaServers();
        QTRY_VERIFY_WITH_TIMEOUT(sidebarLabels(shell).contains(QStringLiteral("Cloud Library")), 20'000);
        QCOMPARE(sidebar->property("focusedIndex").toInt(),
                 sidebar->property("playSomethingIndex").toInt());
    }

    // libmpv plays a remote title over HTTP: the token rides in the request
    // header of the stream and of its subtitle, never in a URL. Needs a
    // display (the OpenGL scene graph) and ffmpeg for the clip.
    void aRemoteTitleStreamsThroughLibmpv()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
            QSKIP("ffmpeg is not installed, so the test clip cannot be made");
        }
        QTemporaryDir media;
        const QString clip = media.filePath(QStringLiteral("clip.mp4"));
        QVERIFY(writeClip(clip));
        MockMediaApi api;
        api.streamFile = clip;
        api.subtitleTracks = {{QStringLiteral("en"), QStringLiteral("srt")},
                              {QStringLiteral("es"), QStringLiteral("vtt")}};
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        Shell shell;
        QVERIFY(start(shell, api));
        if (!rendersWithOpenGl(shell.window)) {
            QSKIP("Scene graph is not running on OpenGL; the libmpv render path cannot run");
        }
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);

        shell.controller->playMediaId(idOf(QStringLiteral("m-1")));
        QPointer<MpvVideoItem> video;
        QTRY_VERIFY_WITH_TIMEOUT(
            (video = qobject_cast<MpvVideoItem *>(
                 shell.window->findChild<QQuickItem *>(QStringLiteral("videoSurface"))))
                && video->duration() > 5.0 && video->position() > 1.0,
            30'000);
        snapshot(shell, "player-stream");

        const QList<MockMediaApi::Logged> streamed = api.requests(QStringLiteral("/api/v1/stream/m-1"));
        QVERIFY(!streamed.isEmpty());
        for (const MockMediaApi::Logged &request : streamed) {
            QCOMPARE(request.authorization, "Bearer " + api.token);
            QVERIFY(request.query.isEmpty());
        }
        // The server's subtitle is a track of the film, fetched the same way.
        QTRY_VERIFY_WITH_TIMEOUT(
            !api.requests(QStringLiteral("/api/v1/subtitles/m-1/0.srt")).isEmpty(), 10'000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !api.requests(QStringLiteral("/api/v1/subtitles/m-1/1.vtt")).isEmpty(), 10'000);
        QVERIFY(api.requests(QStringLiteral("/api/v1/subtitles/m-1/1.srt")).isEmpty());
        for (const QString &path : {QStringLiteral("/api/v1/subtitles/m-1/0.srt"),
                                    QStringLiteral("/api/v1/subtitles/m-1/1.vtt")}) {
            for (const MockMediaApi::Logged &request : api.requests(path)) {
                QCOMPARE(request.authorization, "Bearer " + api.token);
            }
        }

        shell.controller->navigation()->goBack();
        QTRY_VERIFY(shell.controller->navigation()->route() != NavigationController::Route::Player);
    }

    // Removing the server takes its titles and their progress with it.
    void removingTheServerTakesItsTitles()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        api.titles = QJsonArray{api.movie(QStringLiteral("m-1"), QStringLiteral("Harbor Lights"), 1998)};
        Shell shell;
        QVERIFY(start(shell, api));
        QTRY_VERIFY_WITH_TIMEOUT(shell.hasTitle(idOf(QStringLiteral("m-1"))), 20'000);
        shell.controller->servers()->removeServer(kServerId);
        QTRY_VERIFY(!shell.hasTitle(idOf(QStringLiteral("m-1"))));
        QVERIFY(!QDir(QDir(AppPaths::remoteArtworkDirectory()).filePath(kServerId)).exists());
        QTRY_VERIFY(shell.controller->library()->rowCount() == 1);
    }
};

QTEST_MAIN(RemoteShellTest)
#include "tst_remote_shell.moc"
