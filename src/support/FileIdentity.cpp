#include "support/FileIdentity.hpp"

#include <QFile>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#ifdef Q_OS_WIN
// NTFS and ReFS name a file by its volume serial number and file index, the
// same pair a POSIX stat reports as device and inode, and the same for every
// hard link. Opening for no access is enough to read them, and the backup
// flag lets a directory be opened too.
std::optional<FileIdentity> readFileIdentity(const QString &path)
{
    const std::wstring native =
        QString(path).replace(QLatin1Char('/'), QLatin1Char('\\')).toStdWString();
    HANDLE handle = ::CreateFileW(native.c_str(), 0,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION information{};
    const bool read = ::GetFileInformationByHandle(handle, &information) != 0;
    ::CloseHandle(handle);
    if (!read) {
        return std::nullopt;
    }
    return FileIdentity{
        .device = static_cast<quint64>(information.dwVolumeSerialNumber),
        .inode = (static_cast<quint64>(information.nFileIndexHigh) << 32)
            | static_cast<quint64>(information.nFileIndexLow)};
}
#else
std::optional<FileIdentity> readFileIdentity(const QString &path)
{
    struct stat status{};
    if (::stat(QFile::encodeName(path).constData(), &status) != 0) {
        return std::nullopt;
    }
    return FileIdentity{.device = static_cast<quint64>(status.st_dev),
                        .inode = static_cast<quint64>(status.st_ino)};
}
#endif
