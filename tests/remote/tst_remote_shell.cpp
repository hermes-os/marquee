#include <QtTest>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QProcess>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrlQuery>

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
}

class RemoteShellTest final : public QObject
{
    Q_OBJECT

    // The shell starts with one local film and one paired server, as a
    // previous session left them in the config directory.
    [[nodiscard]] bool start(Shell &shell, MockMediaApi &api)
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
                          QJsonObject{{kServerId, QString::fromUtf8(api.token)}})) {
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
