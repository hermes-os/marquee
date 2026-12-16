#include <functional>
#include <memory>

#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>

#include "app/AppPaths.hpp"

// SoftShadow on the software scene graph (the offscreen platform), where it
// is a Canvas `shadowBlur`: a raster convolution on the GUI thread that took
// seconds for a screen of cards and the hidden profile panels. A hidden shadow
// paints nothing, and a shadow already painted is copied, not blurred again.
class SoftShadowTest final : public QObject
{
    Q_OBJECT

    static int canvasCount(QQuickItem *shadow)
    {
        int count = 0;
        std::function<void(QQuickItem *)> walk = [&](QQuickItem *item) {
            if (item->objectName() == QLatin1String("softShadowCanvas")) {
                ++count;
            }
            for (QQuickItem *child : item->childItems()) {
                walk(child);
            }
        };
        walk(shadow);
        return count;
    }

    struct Probe
    {
        QTemporaryDir runtimeRoot;
        QQmlApplicationEngine engine;
        std::unique_ptr<QObject> created;
        QQuickWindow *window{nullptr};

        Probe() { AppPaths::setRuntimeRoot(runtimeRoot.path()); }
        ~Probe()
        {
            created.reset();
            AppPaths::clearRuntimeRoot();
        }
        Probe(const Probe &) = delete;
        Probe &operator=(const Probe &) = delete;

        [[nodiscard]] QQuickItem *item(const char *name) const
        {
            return window->findChild<QQuickItem *>(QLatin1String(name));
        }

        [[nodiscard]] int cached() const
        {
            return window->property("cached").toInt();
        }
    };

    // Three shadows: two alike and a third that differs only in its blur.
    // The window reads the size of the cache the module's shadows share.
    static bool open(Probe &probe)
    {
        QQmlComponent component(&probe.engine);
        component.setData(
            QByteArrayLiteral(
                "import QtQuick\n"
                "import Marquee\n"
                "import \"qrc:/qt/qml/Marquee/qml/components/SoftShadowCache.js\" as Cache\n"
                "Window {\n"
                "    width: 640; height: 260; visible: true; color: \"white\"\n"
                "    property int cached: 0\n"
                "    function count() { cached = Cache.size() }\n"
                "    SoftShadow { objectName: \"first\"; x: 60; y: 60; width: 100; height: 120\n"
                "                 radius: 12; blur: 18; offsetY: 8 }\n"
                "    SoftShadow { objectName: \"second\"; x: 260; y: 60; width: 100; height: 120\n"
                "                 radius: 12; blur: 18; offsetY: 8; visible: false }\n"
                "    SoftShadow { objectName: \"third\"; x: 460; y: 60; width: 100; height: 120\n"
                "                 radius: 12; blur: 10; offsetY: 8; visible: false }\n"
                "}\n"),
            QUrl(QStringLiteral("qrc:/soft-shadow-cache-probe.qml")));
        if (component.isError()) {
            qWarning("%s", qPrintable(component.errorString()));
            return false;
        }
        probe.created.reset(component.create());
        probe.window = qobject_cast<QQuickWindow *>(probe.created.get());
        return probe.window != nullptr && QTest::qWaitForWindowExposed(probe.window);
    }

    static int cachedNow(Probe &probe)
    {
        QMetaObject::invokeMethod(probe.window, "count");
        return probe.cached();
    }

private slots:
    void aHiddenShadowPaintsNothingUntilShown()
    {
        Probe probe;
        QVERIFY(open(probe));
        QQuickItem *first = probe.item("first");
        QQuickItem *second = probe.item("second");
        QVERIFY(first != nullptr && second != nullptr);
        if (first->property("software").toBool() == false) {
            QSKIP("a GPU scene graph blurs with MultiEffect, not the Canvas");
        }
        QTRY_COMPARE(canvasCount(first), 1);
        QCOMPARE(canvasCount(second), 0);

        second->setVisible(true);
        QTRY_COMPARE(canvasCount(second), 1);
        second->setVisible(false);
        QTRY_COMPARE(canvasCount(second), 0);
    }

    void aShadowAlreadyPaintedIsCopiedPixelForPixel()
    {
        Probe probe;
        QVERIFY(open(probe));
        QQuickItem *first = probe.item("first");
        QQuickItem *second = probe.item("second");
        QQuickItem *third = probe.item("third");
        QVERIFY(first != nullptr && second != nullptr && third != nullptr);
        if (first->property("software").toBool() == false) {
            QSKIP("a GPU scene graph blurs with MultiEffect, not the Canvas");
        }
        if (probe.window->devicePixelRatio() != 1.0) {
            QSKIP("shadows are copied only at one device pixel per point");
        }
        QTRY_VERIFY(cachedNow(probe) > 0);
        const int afterFirst = cachedNow(probe);

        second->setVisible(true);
        QTRY_COMPARE(canvasCount(second), 1);
        // A frame for the copy to land in, then no new entry for it.
        QVERIFY(QTest::qWaitForWindowExposed(probe.window));
        QTest::qWait(200);
        QCOMPARE(cachedNow(probe), afterFirst);

        // The copy is the shadow the first one blurred, to the pixel: the
        // two sit 200 points apart on the same white field.
        const QImage frame = probe.window->grabWindow();
        const int reach = qCeil(first->property("reach").toReal());
        const QRect around(60 - reach, 60 - reach, 100 + 2 * reach, 120 + 2 * reach);
        QVERIFY(reach < 60);
        QCOMPARE(frame.copy(around.translated(200, 0)), frame.copy(around));
        // And something is there: the shadow darkens the field below the card.
        QVERIFY(qGray(frame.pixel(110, 60 + 120 + 6)) < 250);

        // A different blur is a different shadow, blurred afresh.
        third->setVisible(true);
        QTRY_COMPARE(canvasCount(third), 1);
        QTRY_COMPARE(cachedNow(probe), afterFirst + 1);
    }
};

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    SoftShadowTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_soft_shadow.moc"
