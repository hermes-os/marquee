#pragma once

// Marquee's app icons, every size every system asks for, made from the one
// master (`Marquee-app-icon.png`, the film-strip M on its purple tile). The
// artwork is only scaled and cropped, never redrawn:
//
//   tile        the master's rounded tile, cropped to a square around it with
//               the transparent margin trimmed. Browser tabs, desktop
//               launchers, Windows, and the web app's plain install icons.
//   full bleed  an opaque square of the tile's own purple with the M in the
//               middle, for icons a system masks into its own shape (Android's
//               maskable icon, the iOS home screen). The square runs past the
//               tile's rounded edge, so the purple beyond the tile's inner
//               area is the master's own nearest pixel there, repeated
//               outwards.
//
// `marquee-app-icons` writes them into the repository; `tst_app_icons` fails
// when a committed icon no longer matches what the master makes.

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QRect>
#include <QString>

namespace appicons {

// Where the master's tile sits: its opaque bounds and its corner radius.
struct Tile {
    QRect bounds;
    int cornerRadius = 0;
};

Tile findTile(const QImage &master);

// The tile, square, at each size, with its transparent corners.
QList<QImage> tileImages(const QImage &master, const QList<int> &sizes);

// An opaque square `size` pixels across showing `frame` times the tile's
// width, centred on the tile: the tile's own purple runs to every edge.
QImage fullBleed(const QImage &master, int size, double frame);

// The Android maskable icon frames 1.2 tiles, which keeps the master's M
// inside the centre circle (80% of the width) any mask keeps.
inline constexpr double kMaskableFrame = 1.2;
// iOS rounds the home-screen icon's corners itself and fills transparency
// with black, so it gets an opaque square a little wider than the tile.
inline constexpr double kAppleTouchFrame = 1.1;

// A Windows .ico holding each image as PNG, the smallest first.
QByteArray icoFile(const QList<QImage> &images);
// The images of an .ico whose entries are PNG (what icoFile writes); empty
// when the data is not one.
QList<QImage> icoImages(const QByteArray &data);

QByteArray pngFile(const QImage &image);

struct IconFile {
    QString path; // relative to the repository root
    QByteArray bytes;
};

// Every app icon file the repository ships, made from the master.
QList<IconFile> renderAll(const QImage &master);

} // namespace appicons
