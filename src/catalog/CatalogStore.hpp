#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include "catalog/CatalogDatabase.hpp"
#include "catalog/LibraryRoot.hpp"
#include "catalog/LibraryScanner.hpp"
#include "catalog/MediaItem.hpp"
#include "catalog/MetadataStore.hpp"
#include "catalog/RemoteTitle.hpp"

/// Reads and writes the library rows of an already migrated catalog. It owns
/// the connection it queries, so one instance belongs to one thread. Every
/// operation throws `std::runtime_error` when the catalog rejects a statement.
class CatalogStore final
{
public:
    /// Opens the catalog at `catalogPath`. Startup migrates the file before the
    /// worker reaches it, so a store that finds an older schema fails loudly on
    /// its first statement instead of writing into a stale shape.
    explicit CatalogStore(const QString &catalogPath);

    CatalogStore(const CatalogStore &) = delete;
    CatalogStore &operator=(const CatalogStore &) = delete;
    CatalogStore(CatalogStore &&) = delete;
    CatalogStore &operator=(CatalogStore &&) = delete;

    /// Returns the stored root for each configured path, creating a row with a
    /// fresh identity for a path the catalog has not seen. A root that is no
    /// longer configured keeps its rows and is simply not returned.
    ///
    /// A configured path is the only identity evidence the catalog has, so a
    /// path it has not seen is always a new library. It is never treated as an
    /// existing root that moved: a stored root missing from disk is the ordinary
    /// unplugged case, so adopting its identity would hand one library's rows,
    /// and later its watch state, to an unrelated directory. Relinking a moved
    /// library needs a settings surface that can state the move outright.
    [[nodiscard]] QVector<LibraryRoot> registerRoots(const QStringList &paths);
    /// Registers both configured lists; each root carries the role of the
    /// list it came from, which the scanner uses to decide what its files are.
    [[nodiscard]] QVector<LibraryRoot> registerRoots(const LibraryRootPaths &paths);

    /// Writes one finished walk in a single transaction. Only a complete walk
    /// may remove rows, and even then it keeps the row of every id in
    /// `result.unreadableIds` (listed files that could not be stat'ed). An
    /// unavailable root records its availability only; a partially readable one
    /// stores what it read. In both cases the rows the root contributed stay
    /// and browsing keeps working.
    void applyScan(const LibraryRoot &root, const LibraryScanner::ScanResult &result);

    /// Every stored item belonging to `roots`, ordered by sort title and then
    /// identity so repeated projections agree. Each carries the TMDB metadata
    /// and cached artwork stored for it, when there is some. Each item carries the point
    /// playing it should start from and any recorded runtime, as `profileId`
    /// saw them; no other profile's progress is read. An empty `profileId`
    /// projects every title as unwatched.
    [[nodiscard]] QVector<MediaItem> projection(const QVector<LibraryRoot> &roots,
                                                const QString &profileId = {});

    /// Records where `profileId` left `mediaId`. A completed title records a
    /// zero position, because its resume point is the beginning; the row still
    /// says it was watched to the end. Throws when the catalog no longer holds
    /// that title, which is what a scan removing a file mid-playback looks
    /// like, and when `profileId` is empty: with no profile chosen there is no
    /// one to save the progress for.
    void recordWatchProgress(const QString &profileId,
                             const QString &mediaId,
                             qint64 positionMs,
                             qint64 durationMs,
                             bool completed);
    /// One stored progress row, as another device syncs it.
    struct WatchProgressRow
    {
        QString mediaId;
        qint64 positionMs{0};
        qint64 durationMs{0};
        bool completed{false};
        QDateTime updatedAt;
    };
    /// Every progress row `profileId` has, in media id order.
    [[nodiscard]] QVector<WatchProgressRow> watchProgress(const QString &profileId);
    /// Stores `row` for `profileId` only when it is newer than the stored
    /// row, keeping the row's own time, so devices that sync the same rows in
    /// any order and any number of times agree. Returns whether it was
    /// written. Throws on an empty profile, title or time.
    bool mergeWatchProgress(const QString &profileId, const WatchProgressRow &row);
    /// Forgets every resume point and completion of `profileId` only,
    /// `WatchProgressStore.swift:126-131`'s `clearAll` on that profile's store;
    /// the titles and every other profile's progress stay. Deleting a profile
    /// removes its progress with the same call.
    void clearWatchProgress(const QString &profileId);
    /// Where cached TMDB artwork lives, so a projection can name the images
    /// that exist. Without it no cached image is ever reported.
    void setMetadataCache(const MetadataStore::CacheDirectories &cache);

    /// The roots the last `registerRoots` call named, so a projection can be
    /// rebuilt without scanning again.
    [[nodiscard]] QVector<LibraryRoot> knownRoots() const;

    // Media servers (src/remote/). A server's root is registered by
    // `registerRoots` from `LibraryRootPaths::servers` and never scanned; its
    // rows change only through these calls.

    /// Stores one catalog answer of server `serverId` in a single
    /// transaction: a full answer replaces the server's rows, a delta
    /// upserts and removes. Nothing is removed while the server says its
    /// own library is unreadable. Every kept title keeps its id, its watch
    /// progress and its cached artwork. Records the cursor for the next sync.
    void applyRemoteCatalog(const QString &serverId, const RemoteCatalogPage &page);
    /// The cursor the last stored answer of `serverId` carried, empty before
    /// the first.
    [[nodiscard]] QString remoteCursor(const QString &serverId);
    /// Forgets the cursor, so the next sync asks for the whole catalog.
    void clearRemoteCursor(const QString &serverId);
    /// Records whether the last attempt to reach `serverId` succeeded. The
    /// rows stay either way.
    void setRemoteReachable(const QString &serverId, bool reachable);
    /// The artwork `serverId` has that is not cached yet, at most `limit`.
    [[nodiscard]] QVector<RemoteArtworkNeed> remoteArtworkNeeds(const QString &serverId,
                                                               int limit);
    /// Records that `kind` artwork of `mediaId` is cached as `fileName` under
    /// the remote artwork directory.
    void setRemoteArtwork(const QString &mediaId, const QString &kind, const QString &fileName);
    /// Server title id to catalog media id, for every title of `serverId`.
    [[nodiscard]] QHash<QString, QString> remoteMediaIds(const QString &serverId);
    /// The subtitle list the catalog carried inline for `mediaId`, as JSON;
    /// empty when there was none.
    [[nodiscard]] QByteArray remoteSubtitles(const QString &mediaId);
    /// Deletes everything of a server the viewer removed: its root, titles,
    /// their progress and its sync state. The cached artwork files are the
    /// caller's to delete.
    void removeRemoteServer(const QString &serverId);
    /// Where cached remote artwork lives; a projection names a cached copy as
    /// a path inside it.
    void setRemoteArtworkDirectory(const QString &directory);

private:
    void applyAvailableScan(const LibraryRoot &root, const QVector<MediaItem> &items,
                            const QSet<QString> &unreadableIds, bool removeMissing);
    void markRootUnavailable(const LibraryRoot &root);
    /// Fills in what only a remote title has: its server ids, metadata,
    /// maturity, length and cached artwork.
    void attachRemote(QVector<MediaItem> &items);

    CatalogDatabase m_database;
    QVector<LibraryRoot> m_knownRoots;
    MetadataStore::CacheDirectories m_metadataCache;
    QString m_remoteArtworkDirectory;
};
