#include "AppIcons.hpp"

#include <QBuffer>
#include <QDataStream>
#include <QIODevice>

#include <algorithm>
#include <cmath>

namespace appicons {

namespace {

constexpr int kOpaque = 128;

const QRgb *row(const QImage &image, int y)
{
    return reinterpret_cast<const QRgb *>(image.constScanLine(y));
}

// The square the tile sits in: its longer side, centred on the tile.
QRect tileSquare(const Tile &tile)
{
    const QRect bounds = tile.bounds;
    const int side = std::max(bounds.width(), bounds.height());
    return {bounds.x() + (bounds.width() - side) / 2, bounds.y() + (bounds.height() - side) / 2, side, side};
}

} // namespace

Tile findTile(const QImage &master)
{
    const QImage image = master.convertToFormat(QImage::Format_ARGB32);
    int left = image.width();
    int top = image.height();
    int right = -1;
    int bottom = -1;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *pixels = row(image, y);
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(pixels[x]) >= kOpaque) {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    if (right < 0) {
        return {};
    }

    Tile tile;
    tile.bounds = QRect(QPoint(left, top), QPoint(right, bottom));
    // A rounded corner of radius r first turns opaque r(1 - 1/sqrt 2) along
    // the diagonal in from the tile's corner.
    const int reach = std::min(tile.bounds.width(), tile.bounds.height()) / 2;
    for (int step = 0; step < reach; ++step) {
        if (qAlpha(row(image, top + step)[left + step]) >= kOpaque) {
            tile.cornerRadius = static_cast<int>(std::lround(step / (1.0 - 1.0 / std::sqrt(2.0))));
            break;
        }
    }
    return tile;
}

QList<QImage> tileImages(const QImage &master, const QList<int> &sizes)
{
    const QImage square = master.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                              .copy(tileSquare(findTile(master)));
    QList<QImage> images;
    for (const int size : sizes) {
        images.append(square.scaled(size, size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .convertToFormat(QImage::Format_ARGB32));
    }
    return images;
}

QImage fullBleed(const QImage &master, int size, double frame)
{
    const QImage source = master.convertToFormat(QImage::Format_ARGB32);
    const Tile found = findTile(source);
    const QRect bounds = found.bounds;
    const QRect square = tileSquare(found);
    const int extent = static_cast<int>(std::lround(frame * square.width()));
    const int left = square.x() + (square.width() - extent) / 2;
    const int top = square.y() + (square.height() - extent) / 2;

    // The tile's inner area: clear of its bevelled rim and rounded corners.
    // A pixel outside it shows the master's nearest pixel on its edge.
    const double inset = 0.05 * square.width();
    const double radius = std::max(
        0.0, std::min(found.cornerRadius, std::min(bounds.width(), bounds.height()) / 2) - inset);
    // (A tile thinner than its inset, which no real master is, shrinks to its
    // centre line.)
    const double innerLeft = std::min(bounds.x() + inset + radius, bounds.x() + bounds.width() / 2.0);
    const double innerRight = std::max(bounds.x() + bounds.width() - inset - radius, innerLeft);
    const double innerTop = std::min(bounds.y() + inset + radius, bounds.y() + bounds.height() / 2.0);
    const double innerBottom = std::max(bounds.y() + bounds.height() - inset - radius, innerTop);

    QImage extended(extent, extent, QImage::Format_RGB32);
    for (int y = 0; y < extent; ++y) {
        auto *out = reinterpret_cast<QRgb *>(extended.scanLine(y));
        for (int x = 0; x < extent; ++x) {
            double px = left + x + 0.5;
            double py = top + y + 0.5;
            const double cx = std::clamp(px, innerLeft, innerRight);
            const double cy = std::clamp(py, innerTop, innerBottom);
            const double dx = px - cx;
            const double dy = py - cy;
            const double distance = std::hypot(dx, dy);
            if (distance > radius) {
                px = cx + dx * radius / distance;
                py = cy + dy * radius / distance;
            }
            const int sx = std::clamp(static_cast<int>(std::floor(px)), 0, source.width() - 1);
            const int sy = std::clamp(static_cast<int>(std::floor(py)), 0, source.height() - 1);
            out[x] = row(source, sy)[sx] | 0xff000000u;
        }
    }
    return extended.scaled(size, size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

QByteArray pngFile(const QImage &image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG", 0); // the smallest file: icons are committed and sent to phones
    return bytes;
}

QByteArray icoFile(const QList<QImage> &images)
{
    QList<QImage> sorted = images;
    std::ranges::sort(sorted, {}, &QImage::width);

    QList<QByteArray> pngs;
    for (const QImage &image : sorted) {
        pngs.append(pngFile(image));
    }

    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    const auto count = static_cast<quint16>(sorted.size());
    stream << quint16(0) << quint16(1) << count;
    auto offset = static_cast<quint32>(6 + 16 * sorted.size());
    for (qsizetype i = 0; i < sorted.size(); ++i) {
        // 0 stands for 256 in the one-byte width and height.
        const auto width = static_cast<quint8>(sorted[i].width() >= 256 ? 0 : sorted[i].width());
        const auto height = static_cast<quint8>(sorted[i].height() >= 256 ? 0 : sorted[i].height());
        const auto length = static_cast<quint32>(pngs[i].size());
        stream << width << height << quint8(0) << quint8(0) << quint16(1) << quint16(32) << length << offset;
        offset += length;
    }
    for (const QByteArray &png : pngs) {
        stream.writeRawData(png.constData(), static_cast<int>(png.size()));
    }
    return data;
}

QList<QImage> icoImages(const QByteArray &data)
{
    QDataStream stream(data);
    stream.setByteOrder(QDataStream::LittleEndian);
    quint16 reserved = 0;
    quint16 type = 0;
    quint16 count = 0;
    stream >> reserved >> type >> count;
    if (stream.status() != QDataStream::Ok || reserved != 0 || type != 1) {
        return {};
    }
    QList<QImage> images;
    for (quint16 i = 0; i < count; ++i) {
        quint8 width = 0;
        quint8 height = 0;
        quint8 colors = 0;
        quint8 zero = 0;
        quint16 planes = 0;
        quint16 bits = 0;
        quint32 length = 0;
        quint32 offset = 0;
        stream >> width >> height >> colors >> zero >> planes >> bits >> length >> offset;
        if (stream.status() != QDataStream::Ok || qsizetype(offset) + qsizetype(length) > data.size()) {
            return {};
        }
        const QImage image = QImage::fromData(data.mid(offset, length), "PNG");
        const int expectedWidth = width == 0 ? 256 : width;
        const int expectedHeight = height == 0 ? 256 : height;
        if (image.isNull() || image.width() != expectedWidth || image.height() != expectedHeight) {
            return {};
        }
        images.append(image);
    }
    return images;
}

QList<IconFile> renderAll(const QImage &master)
{
    QList<IconFile> files;
    const auto add = [&files](const QString &path, const QImage &image) { files.append({path, pngFile(image)}); };

    // The web app (web/manifest.webmanifest, web/index.html, web/sw.js).
    const QList<QImage> web = tileImages(master, {16, 32, 192, 512});
    add(QStringLiteral("web/icons/favicon-16.png"), web[0]);
    add(QStringLiteral("web/icons/favicon-32.png"), web[1]);
    add(QStringLiteral("web/icons/icon-192.png"), web[2]);
    add(QStringLiteral("web/icons/icon-512.png"), web[3]);
    add(QStringLiteral("web/icons/maskable-512.png"), fullBleed(master, 512, kMaskableFrame));
    add(QStringLiteral("web/icons/apple-touch-icon.png"), fullBleed(master, 180, kAppleTouchFrame));

    // Linux: the hicolor theme's fixed sizes (cmake/Packaging.cmake).
    const QList<int> linuxSizes{16, 24, 32, 48, 64, 128, 256, 512};
    const QList<QImage> linux = tileImages(master, linuxSizes);
    for (qsizetype i = 0; i < linuxSizes.size(); ++i) {
        add(QStringLiteral("packaging/linux/icons/marquee-%1.png").arg(linuxSizes[i]), linux[i]);
    }

    // Windows: the executable's and the installer's icon.
    files.append({QStringLiteral("packaging/windows/marquee.ico"),
                  icoFile(tileImages(master, {16, 24, 32, 48, 64, 128, 256}))});
    return files;
}

} // namespace appicons
