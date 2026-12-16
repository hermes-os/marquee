#pragma once

#include <QMetaType>
#include <QString>
#include <QStringList>

/// A configured library location. The identity is generated once and stored, so
/// catalog rows survive the same directory being remounted under different
/// device details.
struct LibraryRoot
{
    /// LibraryState.swift:451-460 walks each configured folder under the role
    /// of the list it came from, and that role decides what its files are. A
    /// media server (`Remote`) is no folder at all: its rows come from the
    /// server's catalog, and its identity is the server's id in settings.
    enum class Role { Movies, TvShows, Remote };

    QString id;
    QString path;
    QString displayName;
    bool available{false};
    Role role{Role::Movies};
};

/// The configured folders, split the way UserSettings.swift:155-156 stores
/// them, and the media servers that are switched on. The worker registers
/// every list in one refresh so a single projection covers the whole library.
struct LibraryRootPaths
{
    QStringList movies;
    QStringList tvShows;
    /// Ids of the enabled media servers (`RemoteServers`).
    QStringList servers{};

    bool operator==(const LibraryRootPaths &) const = default;
};
Q_DECLARE_METATYPE(LibraryRootPaths)

/// The catalog path a media server's root is stored under. It names no
/// folder: the prefix can never be an absolute path on any system.
[[nodiscard]] inline QString remoteRootPath(const QString &serverId)
{
    return QStringLiteral("marquee-remote:") + serverId;
}

/// The catalog id of a media server's title: unique across servers, and the
/// same on every sync, so watch progress stays with it.
[[nodiscard]] inline QString remoteMediaId(const QString &serverId, const QString &remoteId)
{
    return QStringLiteral("r:%1:%2").arg(serverId, remoteId);
}
