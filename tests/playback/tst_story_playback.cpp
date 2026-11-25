#include <clocale>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "app/AppPaths.hpp"
#include "app/ApplicationController.hpp"
#include "models/LibraryModel.hpp"
#include "navigation/NavigationController.hpp"
#include "playback/MpvVideoItem.hpp"
#include "playback/PlayerController.hpp"
#include "profiles/ProfileStore.hpp"
#include "story/StorySession.hpp"

// Bandersnatch in the shipped player screen: the choice point over the
// picture, the remote and the pointer on it, the stop and the jump, and where
// each profile's story resumes. libmpv does not render on this platform, so
// the file's clock and its halts are delivered through the item's own slots,
// the way tst_playback delivers libmpv's reports.
namespace
{
constexpr double kMasterSeconds = 18734.24;
constexpr double kCutSeconds = 93 * 60.0;

// A small y4m stand-in; nothing reads its frames here.
[[nodiscard]] bool writeClip(const QString &path)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.write(QByteArrayLiteral("YUV4MPEG2 W16 H16 F1:1 Ip A1:1 C420mpeg2\n"));
    const QByteArray frame = QByteArrayLiteral("FRAME\n") + QByteArray(16 * 16 * 3 / 2, '\x80');
    for (int index = 0; index < 30; ++index) {
        file.write(frame);
    }
    file.close();
    return file.error() == QFileDevice::NoError;
}
} // namespace

class StoryPlaybackTest final : public QObject
{
    Q_OBJECT

    struct RuntimeRootScope
    {
        explicit RuntimeRootScope(const QString &path) { AppPaths::setRuntimeRoot(path); }
        ~RuntimeRootScope() { AppPaths::clearRuntimeRoot(); }
        RuntimeRootScope(const RuntimeRootScope &) = delete;
        RuntimeRootScope &operator=(const RuntimeRootScope &) = delete;
    };

    struct Env
    {
        QTemporaryDir runtimeRoot;
        QTemporaryDir movies;
        RuntimeRootScope paths{runtimeRoot.path()};
        ApplicationController controller;
        QQmlApplicationEngine engine;
        QQuickWindow *window{nullptr};
        QString filmId;
        QString otherId;
        QString profileId;
    };

    /// Walks the visual tree, which also holds what a Repeater made: those
    /// items are not QObject children of the scene.
    [[nodiscard]] static QQuickItem *findItem(QQuickItem *item, const QString &name)
    {
        if (item->objectName() == name) {
            return item;
        }
        for (QQuickItem *child : item->childItems()) {
            if (QQuickItem *found = findItem(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    [[nodiscard]] static QQuickItem *itemNamed(QQuickWindow *window, const char *name)
    {
        return findItem(window->contentItem(), QLatin1String(name));
    }

    [[nodiscard]] static QString idOf(Env &env, const QString &title)
    {
        LibraryModel *library = env.controller.library();
        for (int row = 0; row < library->rowCount(); ++row) {
            const QModelIndex index = library->index(row, 0);
            if (library->data(index, LibraryModel::TitleRole).toString() == title) {
                return library->data(index, LibraryModel::IdRole).toString();
            }
        }
        return {};
    }

    [[nodiscard]] bool open(Env &env)
    {
        if (!writeClip(env.movies.path()
                       + QStringLiteral("/Black Mirror Bandersnatch (2018)/"
                                        "Black Mirror Bandersnatch (2018).mkv"))
            || !writeClip(env.movies.path() + QStringLiteral("/Arrival (2016)/Arrival (2016).mkv"))) {
            return false;
        }
        env.controller.setStartFullscreen(false);
        env.controller.setTemporaryLibraryRoot(env.movies.path());
        env.engine.rootContext()->setContextProperty(QStringLiteral("appController"),
                                                     &env.controller);
        env.engine.loadFromModule(QStringLiteral("Marquee"), QStringLiteral("Main"));
        if (env.engine.rootObjects().size() != 1) {
            return false;
        }
        env.window = qobject_cast<QQuickWindow *>(env.engine.rootObjects().front());
        if (env.window == nullptr
            || !QTest::qWaitFor([&env] { return env.controller.library()->rowCount() == 2; },
                                30000)) {
            return false;
        }
        env.filmId = idOf(env, QStringLiteral("Black Mirror Bandersnatch"));
        env.otherId = idOf(env, QStringLiteral("Arrival"));
        env.profileId =
            env.controller.profiles()->profileAt(0).value(QStringLiteral("profileId")).toString();
        return !env.filmId.isEmpty() && !env.otherId.isEmpty() && choose(env, env.profileId);
    }

    [[nodiscard]] static bool choose(Env &env, const QString &profileId)
    {
        return env.controller.chooseProfile(profileId)
            && QTest::qWaitFor([&env] { return !env.controller.profileExitInFlight(); }, 30000);
    }

    [[nodiscard]] static MpvVideoItem *play(Env &env, const QString &mediaId, bool fromStart = false)
    {
        env.controller.playMediaId(mediaId, fromStart);
        MpvVideoItem *video = nullptr;
        if (!QTest::qWaitFor([&] {
                video = env.window->findChild<MpvVideoItem *>(QStringLiteral("videoSurface"));
                return video != nullptr && itemNamed(env.window, "playerScreen") != nullptr
                    && env.controller.player()->mediaId() == mediaId;
            }, 30000)) {
            return nullptr;
        }
        // libmpv answers the item's subscriptions shortly after it starts,
        // with a length of 0 for a file it has not opened; that answer must
        // be in before the clock is set by hand.
        QTest::qWait(600);
        return video;
    }

    static bool clockAt(MpvVideoItem *video, double position, double duration = kMasterSeconds)
    {
        return QMetaObject::invokeMethod(video, "setDurationValue", Q_ARG(double, duration))
            && QMetaObject::invokeMethod(video, "setPositionValue", Q_ARG(double, position));
    }

    static void showHud(QQuickWindow *window)
    {
        QMetaObject::invokeMethod(itemNamed(window, "playerScreen"), "revealHud");
    }

    [[nodiscard]] static StorySession *story(Env &env)
    {
        return env.controller.player()->story();
    }

    [[nodiscard]] static bool overlayUp(QQuickWindow *window)
    {
        QQuickItem *overlay = itemNamed(window, "storyChoiceOverlay");
        return overlay != nullptr && overlay->isVisible() && overlay->opacity() > 0.99;
    }

    [[nodiscard]] static QString text(QQuickWindow *window, const char *name)
    {
        QQuickItem *item = itemNamed(window, name);
        return item == nullptr ? QString() : item->property("text").toString();
    }

    [[nodiscard]] static QPoint centreOf(QQuickItem *item)
    {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    }

    /// Leaves the player and waits for its screen to go, so the next play
    /// cannot find the old surface.
    static void leave(Env &env)
    {
        const QPointer<MpvVideoItem> old =
            env.window->findChild<MpvVideoItem *>(QStringLiteral("videoSurface"));
        env.controller.navigation()->goBack();
        QTRY_VERIFY(env.controller.navigation()->route() != NavigationController::Route::Player);
        waitGone(old);
    }

    static void waitGone(const QPointer<MpvVideoItem> &old)
    {
        QTRY_VERIFY_WITH_TIMEOUT(
            [&old] {
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                return old.isNull();
            }(),
            10000);
    }

    [[nodiscard]] static QJsonObject savedStories()
    {
        QFile file(AppPaths::storiesFile());
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(file.readAll()).object().value(QLatin1String("profiles")).toObject();
    }

private slots:
    void theMasterPlaysAsAStoryAndOtherFilmsDoNot()
    {
        Env env;
        QVERIFY(open(env));

        // An ordinary film is never a candidate.
        MpvVideoItem *video = play(env, env.otherId);
        QVERIFY(video != nullptr);
        QVERIFY(!story(env)->candidate());
        QVERIFY(clockAt(video, 140.0, 6960.0));
        QVERIFY(!story(env)->active());
        QVERIFY(!overlayUp(env.window));

        // The film by its title and year is a candidate until its length is
        // known; the 93-minute cut then plays as a film, with its bar.
        video = play(env, env.filmId);
        QVERIFY(story(env)->candidate());
        QVERIFY(clockAt(video, 140.0, kCutSeconds));
        QVERIFY(!story(env)->active());
        QTest::qWait(200);
        QVERIFY(!overlayUp(env.window));
        showHud(env.window);
        QTRY_VERIFY(itemNamed(env.window, "playerScrim")->isVisible());
        QVERIFY(itemNamed(env.window, "playerProgress")->isVisible());
        QCOMPARE(video->stopPosition(), 0.0);
        leave(env);

        // The five-hour master is the story: no bar, the story's own clock.
        video = play(env, env.filmId);
        QVERIFY(clockAt(video, 0.04));
        QTRY_VERIFY(story(env)->active());
        showHud(env.window);
        QTRY_VERIFY(itemNamed(env.window, "playerScrim")->isVisible());
        QVERIFY(!itemNamed(env.window, "playerProgress")->isVisible());
        QVERIFY(clockAt(video, 61.0));
        QTRY_COMPARE(text(env.window, "playerClock"), QStringLiteral("1:01"));
    }

    void theRemotePicksAChoiceAndTheFilmJumpsAtTheSegmentEnd()
    {
        Env env;
        QVERIFY(open(env));
        MpvVideoItem *video = play(env, env.filmId);
        QVERIFY(video != nullptr);
        QVERIFY(clockAt(video, 0.04));
        QTRY_VERIFY(story(env)->active());

        // The cereal question: labels and timer over the picture at 2:19.52.
        QVERIFY(clockAt(video, 139.0));
        QVERIFY(!overlayUp(env.window));
        QVERIFY(clockAt(video, 140.0));
        QTRY_VERIFY(overlayUp(env.window));
        QCOMPARE(text(env.window, "storyChoiceLabel0"), QStringLiteral("SUGAR PUFFS"));
        QCOMPARE(text(env.window, "storyChoiceLabel1"), QStringLiteral("FROSTIES"));
        QQuickItem *timer = itemNamed(env.window, "storyChoiceTimer");
        const double fullWidth = timer->width();
        QVERIFY(fullWidth > 0.0);
        QVERIFY(clockAt(video, 145.0));
        QTRY_VERIFY(timer->width() < fullWidth * 0.6);
        // The HUD stays down under the question.
        showHud(env.window);
        QTRY_VERIFY(!itemNamed(env.window, "playerScrim")->isVisible());

        // Pausing changes nothing about the question.
        QMetaObject::invokeMethod(video, "setPausedValue", Q_ARG(bool, true));
        QTest::qWait(100);
        QVERIFY(story(env)->choiceVisible());
        QMetaObject::invokeMethod(video, "setPausedValue", Q_ARG(bool, false));

        // Right lights FROSTIES; Enter takes it. 1D is far away in the file,
        // so the file now stops at 1A's end.
        QTest::keyClick(env.window, Qt::Key_Right);
        QCOMPARE(story(env)->selectedIndex(), 1);
        QCOMPARE(video->stopPosition(), 0.0);
        QTest::keyClick(env.window, Qt::Key_Return);
        QCOMPARE(story(env)->takenIndex(), 1);
        QCOMPARE(video->stopPosition(), 153.52);
        QTRY_VERIFY(!itemNamed(env.window, "storyChoiceOverlay")->isVisible());
        // Enter was the pick, not a pause.
        QVERIFY(!video->paused());

        // The file halts on 1A's last frame and the story seeks to 1D.
        QSignalSpy seeks(story(env), &StorySession::seekRequested);
        QSignalSpy ended(video, &MpvVideoItem::playbackEnded);
        QVERIFY(clockAt(video, 153.48));
        QVERIFY(QMetaObject::invokeMethod(video, "stopReached"));
        QCOMPARE(seeks.count(), 1);
        QCOMPARE(seeks.at(0).at(0).toDouble(), 5442.48);
        QCOMPARE(story(env)->segmentId(), QStringLiteral("1D"));
        QVERIFY(video->stopPosition() != 153.52);
        QCOMPARE(ended.count(), 0);
        QCOMPARE(env.controller.navigation()->route(), NavigationController::Route::Player);
        QVERIFY(clockAt(video, 5442.52));
        QCOMPARE(story(env)->segmentId(), QStringLiteral("1D"));
        QTRY_COMPARE(text(env.window, "playerClock"), QStringLiteral("2:33"));
    }

    void thePointerPicksAndTheDefaultTimesOut()
    {
        Env env;
        QVERIFY(open(env));
        MpvVideoItem *video = play(env, env.filmId);
        QVERIFY(clockAt(video, 0.04));
        QTRY_VERIFY(story(env)->active());

        // No pick: the labels go at 2:29.52 and SUGAR PUFFS holds; 1E follows
        // 1A in the file, so it plays on without a seek.
        QVERIFY(clockAt(video, 140.0));
        QTRY_VERIFY(overlayUp(env.window));
        QSignalSpy seeks(story(env), &StorySession::seekRequested);
        QVERIFY(clockAt(video, 150.0));
        QVERIFY(!story(env)->choiceVisible());
        QVERIFY(clockAt(video, 153.56));
        QCOMPARE(story(env)->segmentId(), QStringLiteral("1E"));
        QCOMPARE(seeks.count(), 0);

        // The tape question in 1E: a click takes NOW 2.
        QVERIFY(clockAt(video, 195.0));
        QTRY_VERIFY(overlayUp(env.window));
        QQuickItem *second = itemNamed(env.window, "storyChoice1");
        QVERIFY(second != nullptr);
        QTRY_VERIFY(second->width() > 0);
        QTest::mouseMove(env.window, centreOf(second));
        QTest::mouseClick(env.window, Qt::LeftButton, Qt::NoModifier, centreOf(second));
        QTRY_COMPARE(story(env)->takenIndex(), 1);
        QCOMPARE(story(env)->stopPosition(), 207.24);
    }

    void eachProfileResumesItsOwnStory()
    {
        Env env;
        QVERIFY(open(env));
        MpvVideoItem *video = play(env, env.filmId);
        QVERIFY(clockAt(video, 0.04));
        QTRY_VERIFY(story(env)->active());
        QVERIFY(clockAt(video, 140.0));
        QTRY_VERIFY(story(env)->choiceVisible());
        QVERIFY(QMetaObject::invokeMethod(story(env), "choose", Q_ARG(int, 1)));
        QVERIFY(clockAt(video, 153.48));
        QVERIFY(QMetaObject::invokeMethod(video, "stopReached"));
        QVERIFY(clockAt(video, 5442.52));
        // 1D (FROSTIES) runs 53.7 s; half a minute into it.
        QVERIFY(clockAt(video, 5442.52 + 30.0));
        QCOMPARE(story(env)->segmentId(), QStringLiteral("1D"));

        // Escape hides the HUD, the next Escape leaves; the story is kept.
        const QPointer<MpvVideoItem> surface = video;
        QQuickItem *screen = itemNamed(env.window, "playerScreen");
        screen->forceActiveFocus();
        QTest::keyClick(env.window, Qt::Key_Escape);
        if (env.controller.navigation()->route() == NavigationController::Route::Player) {
            QTest::keyClick(env.window, Qt::Key_Escape);
        }
        QTRY_VERIFY(env.controller.navigation()->route() != NavigationController::Route::Player);
        waitGone(surface);
        const QJsonObject saved =
            savedStories().value(env.profileId).toObject().value(env.filmId).toObject();
        QCOMPARE(saved.value(QLatin1String("segment")).toString(), QStringLiteral("1D"));
        QCOMPARE(saved.value(QLatin1String("elapsedMs")).toInteger(), 153520);

        // Watch history holds the story's time against a typical path's
        // length, not the file's five hours.
        const std::optional<MediaItem> row = env.controller.library()->itemForId(env.filmId);
        QVERIFY(row.has_value());
        QCOMPARE(row->durationSeconds, qint64{90 * 60});
        QVERIFY2(row->resumePositionMs >= 183000 && row->resumePositionMs < 184000,
                 qPrintable(QString::number(row->resumePositionMs)));
        QVERIFY(!row->watched);

        // Coming back opens at 1D's first frame with the story where it was.
        video = play(env, env.filmId);
        QCOMPARE(env.controller.player()->startPosition(), 5442.48);
        QVERIFY(clockAt(video, 0.0));
        QVERIFY(clockAt(video, 5442.5));
        QTRY_VERIFY(story(env)->active());
        QCOMPARE(story(env)->segmentId(), QStringLiteral("1D"));
        QVERIFY(story(env)->elapsed() >= 153.0);
        leave(env);

        // Another profile has its own story, from the beginning.
        const QVariantMap first = env.controller.profiles()->profileAt(0);
        const QString second = env.controller.profiles()->addProfile(
            QStringLiteral("Second"), first.value(QStringLiteral("avatarIcon")).toString(),
            first.value(QStringLiteral("avatarColor")).toString(),
            static_cast<int>(ProfileStore::Maturity::Adult));
        QVERIFY(choose(env, second));
        video = play(env, env.filmId);
        QCOMPARE(env.controller.player()->startPosition(), 0.0);
        leave(env);

        // Back on the first profile its story is still there; Beginning
        // starts it over.
        QVERIFY(choose(env, env.profileId));
        video = play(env, env.filmId);
        QCOMPARE(env.controller.player()->startPosition(), 5442.48);
        leave(env);
        video = play(env, env.filmId, true);
        QCOMPARE(env.controller.player()->startPosition(), 0.0);
        QVERIFY(clockAt(video, 0.04));
        QTRY_VERIFY(story(env)->active());
        QCOMPARE(story(env)->segmentId(), QStringLiteral("1A"));
        leave(env);
        QCOMPARE(savedStories()
                     .value(env.profileId)
                     .toObject()
                     .value(env.filmId)
                     .toObject()
                     .value(QLatin1String("segment"))
                     .toString(),
                 QStringLiteral("1A"));
    }

    void theCreditsLeaveThePlayerAndMarkTheFilmWatched()
    {
        Env env;
        QVERIFY(open(env));
        // A story saved at the ending that offers its credits.
        {
            QFile file(AppPaths::storiesFile());
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QJsonObject bookmark{{QStringLiteral("segment"), QStringLiteral("SS51")},
                                       {QStringLiteral("state"), QJsonObject()},
                                       {QStringLiteral("elapsedMs"), 3600000}};
            file.write(QJsonDocument(QJsonObject{
                           {QStringLiteral("profiles"),
                            QJsonObject{{env.profileId,
                                         QJsonObject{{env.filmId, bookmark}}}}}})
                           .toJson());
        }
        MpvVideoItem *video = play(env, env.filmId);
        QCOMPARE(env.controller.player()->startPosition(), 2719.04);
        QVERIFY(clockAt(video, 2719.1));
        QTRY_VERIFY(story(env)->active());
        QCOMPARE(story(env)->segmentId(), QStringLiteral("SS51"));

        // The ending's offer: FOLLOW COLIN or EXIT TO CREDITS, which jumps at
        // once.
        QVERIFY(clockAt(video, 2726.0));
        QTRY_VERIFY(story(env)->choiceVisible());
        QCOMPARE(story(env)->choices().at(1), QStringLiteral("EXIT TO CREDITS"));
        QSignalSpy seeks(story(env), &StorySession::seekRequested);
        QSignalSpy progress(env.controller.player(), &PlayerController::progressRecorded);
        QTest::keyClick(env.window, Qt::Key_Right);
        QTest::keyClick(env.window, Qt::Key_Return);
        QCOMPARE(seeks.count(), 1);
        QCOMPARE(seeks.at(0).at(0).toDouble(), 18646.2);
        QCOMPARE(story(env)->segmentId(), QStringLiteral("0cr2"));
        QVERIFY(clockAt(video, 18646.3));

        // Fifteen seconds into the credits the story leaves the player.
        QVERIFY(clockAt(video, 18661.3));
        QTRY_VERIFY(env.controller.navigation()->route() != NavigationController::Route::Player);
        // Watched: the row is complete, at the beginning, a typical path long.
        QVERIFY(!progress.isEmpty());
        const QList<QVariant> last = progress.constLast();
        QCOMPARE(last.at(0).toString(), env.filmId);
        QCOMPARE(last.at(1).toLongLong(), qint64{0});
        QCOMPARE(last.at(2).toLongLong(), qint64{90 * 60 * 1000});
        QVERIFY(last.at(3).toBool());
        // The next viewing starts at the beginning, remembering the story.
        const QJsonObject saved =
            savedStories().value(env.profileId).toObject().value(env.filmId).toObject();
        QCOMPARE(saved.value(QLatin1String("segment")).toString(), QStringLiteral("1A"));
        QVERIFY(saved.value(QLatin1String("finished")).toBool());
    }

    // Opt-in, display-backed: the choice point over the real file playing in
    // libmpv, and the jump after a pick, saved as images. It needs a
    // 5:12:14.24 file under `MARQUEE_STORY_LIBRARY` named as the film is and
    // an OpenGL session; it writes into `MARQUEE_STORY_CAPTURE_DIR`
    // (docs/RUNTIME_SMOKE_TEST.md says how to make the synthetic master).
    void captureTheChoiceOverThePlayingMasterAndTheJump()
    {
        const QString library = qEnvironmentVariable("MARQUEE_STORY_LIBRARY");
        const QString captures = qEnvironmentVariable("MARQUEE_STORY_CAPTURE_DIR");
        if (library.isEmpty() || captures.isEmpty()) {
            QSKIP("Set MARQUEE_STORY_LIBRARY and MARQUEE_STORY_CAPTURE_DIR to capture");
        }
        QTemporaryDir runtimeRoot;
        RuntimeRootScope paths{runtimeRoot.path()};
        ApplicationController controller;
        QQmlApplicationEngine engine;
        controller.setStartFullscreen(false);
        controller.setTemporaryLibraryRoot(library);
        engine.rootContext()->setContextProperty(QStringLiteral("appController"), &controller);
        engine.loadFromModule(QStringLiteral("Marquee"), QStringLiteral("Main"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window != nullptr);
        window->resize(1280, 720);
        if (window->rendererInterface() == nullptr
            || window->rendererInterface()->graphicsApi() != QSGRendererInterface::OpenGL) {
            QSKIP("Scene graph is not running on OpenGL; the libmpv render path cannot run");
        }
        QTRY_VERIFY_WITH_TIMEOUT(controller.library()->rowCount() > 0, 30000);
        QString filmId;
        for (int row = 0; row < controller.library()->rowCount(); ++row) {
            const QModelIndex index = controller.library()->index(row, 0);
            if (controller.library()->data(index, LibraryModel::TitleRole).toString()
                == QStringLiteral("Black Mirror Bandersnatch")) {
                filmId = controller.library()->data(index, LibraryModel::IdRole).toString();
            }
        }
        QVERIFY2(!filmId.isEmpty(), "The library has no Black Mirror Bandersnatch (2018)");
        QVERIFY(controller.chooseProfile(
            controller.profiles()->profileAt(0).value(QStringLiteral("profileId")).toString()));
        QTRY_VERIFY(!controller.profileExitInFlight());

        controller.playMediaId(filmId, true);
        MpvVideoItem *video = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (video = window->findChild<MpvVideoItem *>(QStringLiteral("videoSurface"))) != nullptr,
            30000);
        video->useNullAudioOutputForTest();
        StorySession *story = controller.player()->story();
        QTRY_VERIFY_WITH_TIMEOUT(story->active(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(video->position() > 0.5, 30000);

        // Up to the cereal question, three seconds into its timer.
        QVERIFY(video->seekAbsolute(139.0));
        QTRY_VERIFY_WITH_TIMEOUT(story->choiceVisible() && video->position() > 142.5, 30000);
        QDir().mkpath(captures);
        QVERIFY(window->grabWindow().save(captures + QStringLiteral("/1-choice-over-video.png")));

        // FROSTIES, taken from the remote; the file plays 1A out, halts on its
        // last frame and jumps to 1D, an hour and a half on.
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(story->selectedIndex(), 1);
        QTest::qWait(300);
        QVERIFY(window->grabWindow().save(captures + QStringLiteral("/2-frosties-lit.png")));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(video->stopPosition(), 153.52);
        QTRY_VERIFY_WITH_TIMEOUT(story->segmentId() == QStringLiteral("1D")
                                     && video->position() > 5443.5,
                                 30000);
        QMetaObject::invokeMethod(itemNamed(window, "playerScreen"), "revealHud");
        QTest::qWait(500);
        QVERIFY(window->grabWindow().save(captures + QStringLiteral("/3-after-the-jump.png")));
        controller.navigation()->goBack();
    }
};

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    // The player surface builds a libmpv core, which refuses to start under a
    // locale whose decimal separator is not a dot.
    std::setlocale(LC_NUMERIC, "C");
    StoryPlaybackTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_story_playback.moc"
