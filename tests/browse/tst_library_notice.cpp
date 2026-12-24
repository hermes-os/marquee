#include <functional>
#include <memory>

#include <QDir>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>

#include "app/AppPaths.hpp"

// Home's LibraryNotice at narrow widths, with all four of its parts (missing
// folders, unreachable servers, a server's offline drive, servers that need
// attention) and many names. Nothing in it may reach past its right edge;
// every heading, hint and line of a server that needs attention reads whole
// (a path or a name may elide in its middle); and its height follows its
// wrapped text. The shipped module's component is loaded, as Home loads it.
// A screenshot of each width goes to MARQUEE_TEST_SHOTS when it is set.
class LibraryNoticeTest final : public QObject
{
    Q_OBJECT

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
    };

    static bool open(Probe &probe, int width, bool leanBack)
    {
        QQmlComponent component(&probe.engine);
        component.setData(
            QStringLiteral(
                "import QtQuick\n"
                "import Marquee\n"
                "Window {\n"
                "    width: %1; height: 1400; visible: true; color: \"black\"\n"
                "    LibraryNotice {\n"
                "        objectName: \"notice\"\n"
                "        width: parent.width\n"
                "        height: implicitHeight\n"
                "        leanBack: %2\n"
                "        roots: [\"/home/alex/Videos/A Very Long Folder Name For Movies\",\n"
                "                \"/run/media/alex/Backup Drive/TV Shows\",\n"
                "                \"/home/alex/Videos/Concerts\", \"/home/alex/Videos/Kids\"]\n"
                "        servers: [\"Living Room Server With A Long Name\", \"Den\"]\n"
                "        drives: [\"Attic Tape Machine\", \"Den\", \"Office\", \"Garage\"]\n"
                "        attention: [\"Porch: The server no longer accepts this device. Pair it again.\",\n"
                "                    \"Loft: The address redirects elsewhere (302), and Marquee does not "
                "follow it. Check the server's address, and any sign-in in front of it.\"]\n"
                "    }\n"
                "}\n")
                .arg(width)
                .arg(leanBack ? QStringLiteral("true") : QStringLiteral("false"))
                .toUtf8(),
            QUrl(QStringLiteral("qrc:/library-notice-probe.qml")));
        if (component.isError()) {
            qWarning("%s", qPrintable(component.errorString()));
            return false;
        }
        probe.created.reset(component.create());
        probe.window = qobject_cast<QQuickWindow *>(probe.created.get());
        return probe.window != nullptr && QTest::qWaitForWindowExposed(probe.window);
    }

    static void walk(QQuickItem *item, const std::function<void(QQuickItem *)> &visit)
    {
        visit(item);
        for (QQuickItem *child : item->childItems()) {
            walk(child, visit);
        }
    }

private slots:
    void fitsNarrowWidths_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<bool>("leanBack");
        for (const int width : {320, 360, 390}) {
            QTest::addRow("%d", width) << width << false;
            QTest::addRow("%d lean back", width) << width << true;
        }
    }

    void fitsNarrowWidths()
    {
        QFETCH(int, width);
        QFETCH(bool, leanBack);
        Probe probe;
        QVERIFY(open(probe, width, leanBack));
        auto *notice = probe.window->findChild<QQuickItem *>(QStringLiteral("notice"));
        QVERIFY(notice != nullptr);
        QTRY_VERIFY(notice->height() > 0);
        QCOMPARE(notice->width(), qreal(width));

        int titles = 0;
        int hints = 0;
        int wrappedLines = 0;
        qreal bottom = 0;
        QStringList problems;
        walk(notice, [&](QQuickItem *item) {
            if (!item->isVisible() || item == notice) {
                return;
            }
            const QRectF box = item->mapRectToItem(notice, QRectF(0, 0, item->width(),
                                                                  item->height()));
            if (box.left() < 0 || box.right() > notice->width() + 0.5) {
                problems.push_back(QStringLiteral("%1 spans %2..%3 of %4")
                                       .arg(item->objectName())
                                       .arg(box.left())
                                       .arg(box.right())
                                       .arg(notice->width()));
            }
            // A line that neither wraps nor elides paints past its own box.
            if (item->inherits("QQuickText") && item->property("wrapMode").toInt() == 0
                && item->property("elide").toInt() == 0
                && item->implicitWidth() > item->width() + 0.5) {
                problems.push_back(QStringLiteral("\"%1\" is %2 px wide in %3")
                                       .arg(item->property("text").toString())
                                       .arg(item->implicitWidth())
                                       .arg(item->width()));
            }
            bottom = qMax(bottom, box.bottom());
            const QString name = item->objectName();
            // A line that wraps (a server that needs attention) says what to
            // put right, so all of it shows.
            if (name == QLatin1String("libraryNoticePath")
                && item->property("wrapMode").toInt() != 0) {
                ++wrappedLines;
                if (item->property("truncated").toBool()
                    || item->implicitHeight() > item->height() + 0.5) {
                    problems.push_back(QStringLiteral("line \"%1\" is cut")
                                           .arg(item->property("text").toString()));
                }
            }
            if (name == QLatin1String("libraryNoticeTitle")
                || name == QLatin1String("libraryNoticeHint")
                || name == QLatin1String("libraryNoticeMore")) {
                titles += name == QLatin1String("libraryNoticeTitle") ? 1 : 0;
                hints += name == QLatin1String("libraryNoticeHint") ? 1 : 0;
                if (item->property("truncated").toBool()) {
                    problems.push_back(QStringLiteral("%1 \"%2\" is cut")
                                           .arg(name, item->property("text").toString()));
                }
            }
        });
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
        QCOMPARE(titles, 4);
        QCOMPARE(hints, 4);
        QCOMPARE(wrappedLines, 2);
        // The wrapped text is inside the notice, not under the next row.
        QVERIFY2(bottom <= notice->height() + 0.5,
                 qPrintable(QStringLiteral("content ends at %1, notice at %2")
                                .arg(bottom)
                                .arg(notice->height())));

        if (const QString shots = qEnvironmentVariable("MARQUEE_TEST_SHOTS"); !shots.isEmpty()) {
            QDir().mkpath(shots);
            const QImage image = probe.window->grabWindow();
            image.copy(0, 0, image.width(), qCeil(notice->height() * image.devicePixelRatio()))
                .save(QDir(shots).filePath(QStringLiteral("library-notice-%1%2.png")
                                               .arg(width)
                                               .arg(leanBack ? "-leanback" : "")));
        }
    }
};

QTEST_MAIN(LibraryNoticeTest)
#include "tst_library_notice.moc"
