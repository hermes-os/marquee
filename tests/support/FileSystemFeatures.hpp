#pragma once

#include <QTest>

// File system behaviour some tests stage that Windows does not have. Each
// macro skips the calling test function there, with the reason.

/// `QFile::link` makes a symbolic link on Linux and macOS; on Windows it
/// writes a `.lnk` shortcut, an ordinary file to everything but Explorer.
#ifdef Q_OS_WIN
#define MARQUEE_REQUIRE_SYMLINKS()                                                        \
    QSKIP("QFile::link writes a .lnk shortcut on Windows, not a symbolic link")
#else
#define MARQUEE_REQUIRE_SYMLINKS() static_cast<void>(0)
#endif

/// `QFile::setPermissions` can make a directory unlistable or unwritable on
/// Linux and macOS; NTFS keeps no POSIX mode bits, so neither can be staged.
#ifdef Q_OS_WIN
#define MARQUEE_REQUIRE_POSIX_PERMISSIONS()                                               \
    QSKIP("NTFS keeps no POSIX mode bits: a directory cannot be made unlistable or unwritable")
#else
#define MARQUEE_REQUIRE_POSIX_PERMISSIONS() static_cast<void>(0)
#endif
