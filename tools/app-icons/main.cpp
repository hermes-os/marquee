// Writes Marquee's app icons into the repository from the master artwork:
//
//   cmake --build build/v3-debug --target app-icons
//
// which runs `marquee-app-icons Marquee-app-icon.png <repository root>`.
// Run it after changing the master, and commit what it writes.

#include "AppIcons.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QString>

#include <cstdio>

int main(int argc, char **argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: marquee-app-icons <master.png> <repository root>\n");
        return 2;
    }
    const QString masterPath = QString::fromLocal8Bit(argv[1]);
    const QDir root(QString::fromLocal8Bit(argv[2]));

    const QImage master(masterPath);
    if (master.isNull() || !appicons::findTile(master).bounds.isValid()) {
        std::fprintf(stderr, "marquee-app-icons: %s is not a readable icon with opaque artwork\n",
                     qPrintable(masterPath));
        return 1;
    }

    for (const appicons::IconFile &file : appicons::renderAll(master)) {
        const QString path = root.filePath(file.path);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(file.bytes) != file.bytes.size()) {
            std::fprintf(stderr, "marquee-app-icons: cannot write %s\n", qPrintable(path));
            return 1;
        }
        std::printf("%s\n", qPrintable(file.path));
    }
    return 0;
}
