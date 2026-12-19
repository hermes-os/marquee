#include <QtTest>

#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "AppIcons.hpp"

// Every app icon the repository ships is what the master artwork makes
// (cmake/AppIcons.cmake): a changed master, or an icon edited by hand, fails
// here until `cmake --build <build> --target app-icons` is run and its output
// committed. The web app's manifest, page and service worker name only those
// icons, and the icons a system masks keep the M clear of the mask.

namespace {

QString sourcePath(const QString &relative)
{
    return QStringLiteral(MARQUEE_SOURCE_DIR "/") + relative;
}

QByteArray readSource(const QString &relative)
{
    QFile file(sourcePath(relative));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

QImage master()
{
    return QImage(sourcePath(QStringLiteral("Marquee-app-icon.png")));
}

const QList<appicons::IconFile> &rendered()
{
    static const QList<appicons::IconFile> files = appicons::renderAll(master());
    return files;
}

// Within a few levels per channel: the same artwork scaled by another Qt
// release may round a little differently, a different artwork does not.
QString pixelDifference(const QImage &expected, const QImage &actual)
{
    if (expected.size() != actual.size()) {
        return QStringLiteral("size %1x%2, expected %3x%4")
            .arg(actual.width())
            .arg(actual.height())
            .arg(expected.width())
            .arg(expected.height());
    }
    if (expected.hasAlphaChannel() != actual.hasAlphaChannel()) {
        return QStringLiteral("alpha channel %1, expected %2")
            .arg(actual.hasAlphaChannel())
            .arg(expected.hasAlphaChannel());
    }
    const QImage a = expected.convertToFormat(QImage::Format_ARGB32);
    const QImage b = actual.convertToFormat(QImage::Format_ARGB32);
    constexpr int tolerance = 3;
    for (int y = 0; y < a.height(); ++y) {
        const auto *rowA = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const auto *rowB = reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            const QRgb pa = rowA[x];
            const QRgb pb = rowB[x];
            const int delta = std::max({std::abs(qRed(pa) - qRed(pb)), std::abs(qGreen(pa) - qGreen(pb)),
                                        std::abs(qBlue(pa) - qBlue(pb)), std::abs(qAlpha(pa) - qAlpha(pb))});
            if (delta > tolerance) {
                return QStringLiteral("pixel %1,%2 is %3, expected %4")
                    .arg(x)
                    .arg(y)
                    .arg(pb, 8, 16, QLatin1Char('0'))
                    .arg(pa, 8, 16, QLatin1Char('0'));
            }
        }
    }
    return {};
}

// The M's gilt film-strip edges.
bool isGold(QRgb pixel)
{
    return qRed(pixel) > 150 && qGreen(pixel) > 100 && qBlue(pixel) < 140 && qRed(pixel) > qBlue(pixel) + 60;
}

QSet<QString> generatedWebIcons()
{
    QSet<QString> paths;
    for (const appicons::IconFile &file : rendered()) {
        if (file.path.startsWith(QLatin1String("web/"))) {
            paths.insert(file.path.mid(4));
        }
    }
    return paths;
}

} // namespace

class AppIconsTest final : public QObject
{
    Q_OBJECT

private slots:
    void masterIsReadable()
    {
        const QImage image = master();
        QVERIFY(!image.isNull());
        const appicons::Tile tile = appicons::findTile(image);
        QVERIFY(tile.bounds.isValid());
        QVERIFY(tile.cornerRadius > 0);
    }

    void committedIconsMatchTheMaster_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QByteArray>("expected");
        const QList<appicons::IconFile> &files = rendered();
        QVERIFY(!files.isEmpty());
        for (const appicons::IconFile &file : files) {
            QTest::newRow(qPrintable(file.path)) << file.path << file.bytes;
        }
    }

    void committedIconsMatchTheMaster()
    {
        QFETCH(QString, path);
        QFETCH(QByteArray, expected);
        const QByteArray committed = readSource(path);
        QVERIFY2(!committed.isEmpty(), qPrintable(path + QStringLiteral(" is missing")));

        QList<QImage> expectedImages;
        QList<QImage> committedImages;
        if (path.endsWith(QLatin1String(".ico"))) {
            expectedImages = appicons::icoImages(expected);
            committedImages = appicons::icoImages(committed);
        } else {
            expectedImages = {QImage::fromData(expected, "PNG")};
            committedImages = {QImage::fromData(committed, "PNG")};
        }
        QVERIFY(!expectedImages.isEmpty() && !expectedImages.first().isNull());
        QCOMPARE(committedImages.size(), expectedImages.size());
        for (qsizetype i = 0; i < expectedImages.size(); ++i) {
            QVERIFY2(!committedImages[i].isNull(), qPrintable(path + QStringLiteral(" is not a PNG")));
            const QString difference = pixelDifference(expectedImages[i], committedImages[i]);
            QVERIFY2(difference.isEmpty(),
                     qPrintable(path + QStringLiteral(": ") + difference
                                + QStringLiteral(" (run the app-icons build target and commit its output)")));
        }
    }

    void windowsIconHoldsEachSize()
    {
        const QList<QImage> images = appicons::icoImages(readSource(QStringLiteral("packaging/windows/marquee.ico")));
        QList<int> widths;
        for (const QImage &image : images) {
            QCOMPARE(image.width(), image.height());
            widths.append(image.width());
        }
        QCOMPARE(widths, QList<int>({16, 24, 32, 48, 64, 128, 256}));
    }

    // Android masks the icon to a circle, squircle or rounded square, all of
    // which keep the centre circle 80% of the icon wide.
    void maskableIconKeepsTheMInsideTheSafeZone()
    {
        const QImage icon = QImage::fromData(readSource(QStringLiteral("web/icons/maskable-512.png")), "PNG")
                                .convertToFormat(QImage::Format_ARGB32);
        QCOMPARE(icon.size(), QSize(512, 512));
        const double centre = icon.width() / 2.0;
        const double safeRadius = 0.4 * icon.width();
        int gold = 0;
        double farthest = 0;
        for (int y = 0; y < icon.height(); ++y) {
            const auto *pixels = reinterpret_cast<const QRgb *>(icon.constScanLine(y));
            for (int x = 0; x < icon.width(); ++x) {
                QCOMPARE(qAlpha(pixels[x]), 255);
                if (isGold(pixels[x])) {
                    ++gold;
                    farthest = std::max(farthest, std::hypot(x + 0.5 - centre, y + 0.5 - centre));
                }
            }
        }
        QVERIFY2(gold > 5000, "the M is missing");
        QVERIFY2(farthest <= safeRadius,
                 qPrintable(QStringLiteral("the M reaches %1 px from the centre, past the safe zone's %2")
                                .arg(farthest)
                                .arg(safeRadius)));

        // Full bleed in the tile's purple: the corners a mask cuts away are
        // purple too, not transparent or black.
        for (const QPoint corner : {QPoint(0, 0), QPoint(511, 0), QPoint(0, 511), QPoint(511, 511)}) {
            const QRgb pixel = icon.pixel(corner);
            QVERIFY2(qBlue(pixel) > qGreen(pixel) + 20 && qRed(pixel) > qGreen(pixel),
                     qPrintable(QStringLiteral("corner %1,%2 is not purple").arg(corner.x()).arg(corner.y())));
        }
    }

    // iOS fills an icon's transparent pixels with black.
    void appleTouchIconIsOpaque()
    {
        const QImage icon = QImage::fromData(readSource(QStringLiteral("web/icons/apple-touch-icon.png")), "PNG");
        QCOMPARE(icon.size(), QSize(180, 180));
        QVERIFY(!icon.hasAlphaChannel());
    }

    void manifestNamesOnlyGeneratedIcons()
    {
        const QSet<QString> generated = generatedWebIcons();
        const QJsonObject manifest = QJsonDocument::fromJson(readSource(QStringLiteral("web/manifest.webmanifest"))).object();
        const QJsonArray icons = manifest.value(QStringLiteral("icons")).toArray();
        QVERIFY(!icons.isEmpty());
        bool maskable = false;
        for (const QJsonValue &value : icons) {
            const QJsonObject entry = value.toObject();
            const QString src = entry.value(QStringLiteral("src")).toString();
            QVERIFY2(generated.contains(src), qPrintable(src + QStringLiteral(" is not made from the master")));
            const QImage image = QImage::fromData(readSource(QStringLiteral("web/") + src), "PNG");
            QCOMPARE(entry.value(QStringLiteral("sizes")).toString(),
                     QStringLiteral("%1x%2").arg(image.width()).arg(image.height()));
            maskable = maskable || entry.value(QStringLiteral("purpose")).toString() == QLatin1String("maskable");
        }
        QVERIFY(maskable);
    }

    void pageNamesOnlyGeneratedIcons()
    {
        const QSet<QString> generated = generatedWebIcons();
        const QString page = QString::fromUtf8(readSource(QStringLiteral("web/index.html")));
        static const QRegularExpression link(QStringLiteral("<link\\s+rel=\"(icon|apple-touch-icon)\"\\s+href=\"([^\"]+)\""));
        QSet<QString> rels;
        for (const QRegularExpressionMatch &match : link.globalMatch(page)) {
            rels.insert(match.captured(1));
            QVERIFY2(generated.contains(match.captured(2)),
                     qPrintable(match.captured(2) + QStringLiteral(" is not made from the master")));
        }
        QCOMPARE(rels, QSet<QString>({QStringLiteral("icon"), QStringLiteral("apple-touch-icon")}));
        QVERIFY(page.contains(QLatin1String("href=\"icons/apple-touch-icon.png\"")));
    }

    // The service worker keeps the app shell, icons included, for offline
    // launch; a phone that opened the app before picks up new icons when the
    // worker's shell cache changes name (web/sw.js).
    void serviceWorkerCachesEveryWebIcon()
    {
        const QString worker = QString::fromUtf8(readSource(QStringLiteral("web/sw.js")));
        for (const QString &icon : generatedWebIcons()) {
            QVERIFY2(worker.contains(QStringLiteral("'%1'").arg(icon)),
                     qPrintable(icon + QStringLiteral(" is not in the service worker's shell")));
        }
    }
};

QTEST_GUILESS_MAIN(AppIconsTest)

#include "tst_app_icons.moc"
