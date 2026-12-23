#include <QtTest>

#include <QDir>
#include <QFile>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>

#include "app/AppPaths.hpp"
#include "app/ApplicationController.hpp"
#include "navigation/NavigationController.hpp"
#include "profiles/ProfileStore.hpp"
#include "settings/SettingsStore.hpp"
#include "remote/RemoteServers.hpp"
#include "remote/ServerStore.hpp"
#include "MockMediaApi.hpp"

// Settings' Media Servers section in the shipped module, driven by keys as a
// remote and a keyboard drive it: add a server by its address, pair it with
// the code it shows, switch it off and remove it, all against a real HTTP
// server in this process.
namespace
{
struct Shell
{
    QTemporaryDir runtimeRoot;
    QTemporaryDir library;
    std::unique_ptr<ApplicationController> controller;
    std::unique_ptr<QQmlApplicationEngine> engine;
    QQuickWindow *window = nullptr;
    QQuickItem *screen = nullptr;

    ~Shell()
    {
        engine.reset();
        controller.reset();
        AppPaths::clearRuntimeRoot();
    }
};

/// The first item of that name in the visual tree. A Repeater's delegates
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

[[nodiscard]] QQuickItem *find(const Shell &shell, const char *objectName)
{
    return findIn(shell.window->contentItem(), QString::fromLatin1(objectName));
}

[[nodiscard]] bool focusedIs(const Shell &shell, const char *objectName)
{
    auto *item = find(shell, objectName);
    return item != nullptr && item->property("focused").toBool();
}

/// A property of the named item, or nothing while there is no such item.
[[nodiscard]] QVariant read(const Shell &shell, const char *objectName, const char *property)
{
    auto *item = find(shell, objectName);
    return item == nullptr ? QVariant() : item->property(property);
}

void press(const Shell &shell, Qt::Key key)
{
    QTest::keyClick(shell.window, key);
}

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

/// Types `text` into whatever holds the keys, one key at a time.
void type(const Shell &shell, const QString &text)
{
    for (const QChar character : text) {
        QTest::keyClick(shell.window, character.toLatin1());
    }
}
}

class RemoteSettingsTest final : public QObject
{
    Q_OBJECT

    [[nodiscard]] static bool openSettings(Shell &shell)
    {
        AppPaths::setRuntimeRoot(shell.runtimeRoot.path());
        {
            QFile media(shell.library.path() + QStringLiteral("/Heat.1995.mkv"));
            if (!media.open(QIODevice::WriteOnly) || media.write("media") != 5) {
                return false;
            }
        }
        shell.controller = std::make_unique<ApplicationController>();
        shell.controller->setStartFullscreen(false);
        shell.controller->settings()->setLibraryRoots({shell.library.path()});
        if (shell.controller->profiles()->rowCount() == 0) {
            (void)shell.controller->profiles()->addProfile(
                QStringLiteral("Main"), QStringLiteral("person.fill"), QStringLiteral("#4A90E2"),
                static_cast<int>(ProfileStore::Maturity::Adult));
        }
        if (!shell.controller->chooseProfile(
                shell.controller->profiles()->profileAt(0).value(QStringLiteral("profileId")).toString())
            || !QTest::qWaitFor([&] { return !shell.controller->profileExitInFlight(); })) {
            return false;
        }
        shell.engine = std::make_unique<QQmlApplicationEngine>();
        shell.engine->rootContext()->setContextProperty(QStringLiteral("appController"),
                                                        shell.controller.get());
        shell.engine->loadFromModule(QStringLiteral("Marquee"), QStringLiteral("Main"));
        if (shell.engine->rootObjects().size() != 1) {
            return false;
        }
        shell.window = qobject_cast<QQuickWindow *>(shell.engine->rootObjects().front());
        if (shell.window == nullptr) {
            return false;
        }
        shell.window->resize(1600, 900);
        shell.window->show();
        shell.window->requestActivate();
        if (!QTest::qWaitForWindowExposed(shell.window)) {
            return false;
        }
        shell.controller->navigation()->openRoute(NavigationController::Route::Settings);
        if (!QTest::qWaitFor([&] {
                shell.screen = find(shell, "settingsScroller");
                return shell.screen != nullptr;
            })) {
            return false;
        }
        shell.screen = shell.screen->parentItem();
        // The sidebar holds the remote on arrival; Right hands it over.
        press(shell, Qt::Key_Right);
        return QTest::qWaitFor([&] { return shell.screen->hasActiveFocus(); });
    }

private slots:
    void addsPairsSwitchesOffAndRemovesAServer()
    {
        MockMediaApi api;
        QVERIFY(api.start());
        Shell shell;
        QVERIFY(openSettings(shell));
        QVERIFY(find(shell, "serversSection") != nullptr);
        QVERIFY(read(shell, "serversEmpty", "visible").toBool());
        // Clearing watch history says it reaches media servers only while
        // there is one.
        QVERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());

        // Down past the folder, its Add, the TV Add, Online Metadata and
        // Rescan to Add Media Server.
        for (int step = 0; step < 5; ++step) {
            press(shell, Qt::Key_Down);
        }
        QTRY_VERIFY(focusedIs(shell, "addServerButton"));
        press(shell, Qt::Key_Return);
        QQuickItem *editor = find(shell, "serverEditor");
        QTRY_VERIFY(editor->isVisible());
        QTRY_VERIFY(find(shell, "serverEditorField")->hasActiveFocus());
        // While the editor is open the keys are its own: Down types nothing
        // and moves no focus behind it.
        press(shell, Qt::Key_Down);
        QVERIFY(editor->isVisible());

        type(shell, api.baseUrl());
        press(shell, Qt::Key_Return);
        RemoteServers *servers = shell.controller->servers();
        QTRY_COMPARE(servers->rowCount(), 1);
        const QString id = servers->idAt(0);
        // Added but not paired: a clear would not reach it.
        QVERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());
        // A new server goes straight on to its pairing code.
        QTRY_COMPARE(editor->property("mode").toString(), QStringLiteral("code"));
        QTRY_COMPARE(api.requests(QStringLiteral("/api/v1/pair/start")).size(), 1);
        QTRY_VERIFY(find(shell, "serverEditorField")->hasActiveFocus());
        snapshot(shell, "settings-pairing-code");
        type(shell, api.pairingCode);
        press(shell, Qt::Key_Return);
        QTRY_VERIFY(!editor->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(servers->state(id).status, QStringLiteral("online"), 10'000);
        QTRY_VERIFY(read(shell, "serverStatusText", "text").toString().startsWith(
            QStringLiteral("Connected")));
        QVERIFY(read(shell, "watchHistoryServersNote", "visible").toBool());
        // The page holds the keys again, not the hidden field.
        QTRY_COMPARE(shell.window->activeFocusItem(), shell.screen);
        snapshot(shell, "settings-server-connected");

        // The token is in its own file, not in the list of servers.
        QFile list(AppPaths::serversFile());
        QVERIFY(list.open(QIODevice::ReadOnly));
        QVERIFY(!list.readAll().contains(api.token));

        // The new row takes the place the remote is on; its first control is
        // the switch.
        QTRY_VERIFY(focusedIs(shell, "serverRow"));
        press(shell, Qt::Key_Return);
        QTRY_COMPARE(servers->state(id).status, QStringLiteral("disabled"));
        press(shell, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(servers->state(id).status, QStringLiteral("online"), 10'000);

        // A server that no longer accepts this device is out of a clear's
        // reach until it is paired again, switched off or checked again.
        api.token = QByteArrayLiteral("mq_a_second_token_for_this_device");
        servers->testConnection(id);
        QTRY_COMPARE_WITH_TIMEOUT(servers->state(id).status, QStringLiteral("unpaired"), 10'000);
        QTRY_VERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());
        servers->setEnabled(id, false);
        QCOMPARE(servers->state(id).status, QStringLiteral("disabled"));
        QVERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());
        servers->setEnabled(id, true);
        QCOMPARE(servers->state(id).status, QStringLiteral("checking"));
        QVERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());
        QTRY_COMPARE_WITH_TIMEOUT(servers->state(id).status, QStringLiteral("unpaired"), 10'000);
        QVERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());
        servers->setToken(id, QString::fromUtf8(api.token));
        QTRY_COMPARE_WITH_TIMEOUT(servers->state(id).status, QStringLiteral("online"), 10'000);
        QTRY_VERIFY(read(shell, "watchHistoryServersNote", "visible").toBool());

        // Right steps to Remove (switch, pair, token, test, remove).
        for (int step = 0; step < 4; ++step) {
            press(shell, Qt::Key_Right);
        }
        QTRY_VERIFY(read(shell, "serverRemoveButton", "focused").toBool());
        press(shell, Qt::Key_Return);
        QTRY_COMPARE(servers->rowCount(), 0);
        QTRY_VERIFY(read(shell, "serversEmpty", "visible").toBool());
        QVERIFY(!read(shell, "watchHistoryServersNote", "visible").toBool());
        QTRY_VERIFY(focusedIs(shell, "addServerButton"));
        QVERIFY(ServerStore(AppPaths::serversFile(), AppPaths::serverTokensFile()).token(id).isEmpty());
    }

    // A wrong address says why and adds nothing.
    void aWrongAddressSaysWhy()
    {
        Shell shell;
        QVERIFY(openSettings(shell));
        for (int step = 0; step < 5; ++step) {
            press(shell, Qt::Key_Down);
        }
        QTRY_VERIFY(focusedIs(shell, "addServerButton"));
        press(shell, Qt::Key_Return);
        QTRY_VERIFY(find(shell, "serverEditorField")->hasActiveFocus());
        type(shell, QStringLiteral("ftp://media.example.com"));
        press(shell, Qt::Key_Return);
        QTRY_VERIFY(!read(shell, "serversMessage", "text").toString().isEmpty());
        QCOMPARE(shell.controller->servers()->rowCount(), 0);
        // Escape closes the editor and hands the keys back to the page.
        press(shell, Qt::Key_Escape);
        QTRY_VERIFY(!find(shell, "serverEditor")->isVisible());
        QTRY_COMPARE(shell.window->activeFocusItem(), shell.screen);
        QVERIFY(focusedIs(shell, "addServerButton"));
    }
};

QTEST_MAIN(RemoteSettingsTest)
#include "tst_remote_settings.moc"
