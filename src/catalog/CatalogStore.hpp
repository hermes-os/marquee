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
    /// any order and any number of times agree. A row from before the
    /// profile last cleared the history of the title's root is stored as
    /// cleared, at the time of the clear, so the clear reaches whoever still
    /// held it; a root that came after the clear keeps its rows. Returns
    /// whether anything was written. Throws on an empty profile, title or
    /// time.
    bool mergeWatchProgress(const QString &profileId, const WatchProgressRow &row);
    /// Forgets every resume point and completion of `profileId` only,
    /// `WatchProgressStore.swift:126-131`'s `clearAll` on that profile's store;
    /// the titles and every other profile's progress stay. Each row is kept
    /// as position zero, not watched, at the time of the clear, the shape the
    /// media API already reads as no progress, so a sync carries the clear to
    /// every device instead of bringing their copies back. The clear covers
    /// every root the catalog holds, servers that are away included.
    /// `serverTokens` holds the token of each media server paired now,
    /// switched on or not, by server id: in the same transaction they become
    /// the tokens the servers' state is kept for (`adoptRemoteToken`). So the
    /// clear reaches each of them under that token, and a server first paired
    /// after it, or paired again with another token, keeps its history there,
    /// but for the titles this machine's newer rows, the clear's zero rows
    /// included, replace. Throws on an empty profile.
    void clearWatchHistory(const QString &profileId,
                           const QHash<QString, QByteArray> &serverTokens = {});
    /// Deletes every progress row of `profileId` and the record of its last
    /// clear: the profile itself is gone.
    void deleteWatchProgress(const QString &profileId);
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
    /// Returns whether the answer changed what the library shows: a full
    /// answer, a title stored or removed, or the server's whole library
    /// becoming readable or unreadable, which a delta may say with no title.
    [[nodiscard]] bool applyRemoteCatalog(const QString &serverId, const RemoteCatalogPage &page);
    /// The cursor the last stored answer of `serverId` carried, empty before
    /// the first.
    [[nodiscard]] QString remoteCursor(const QString &serverId);
    /// `serverId`'s state is kept for `token` from now on; the catalog keeps a
    /// short hash of it, never the token. A token other than the one the
    /// state was kept for may show this machine other titles and match its
    /// profiles to other ones there, so the server starts over: its cursor
    /// goes, so the next sync asks for the whole catalog, and so do the clears
    /// of watch history that covered it, so what a profile matched through
    /// the new token holds there is not taken as cleared. The server's titles
    /// and their progress here stay, a clear's zero rows included, and sync
    /// with that profile by time like any progress. State kept for no token
    /// starts over as well: a server with no state yet, or with state from
    /// before the catalog recorded tokens. Every clear records the token of
    /// each server paired then, so a clear that covers such a server was made
    /// while it had no token, and its cursor belongs to no token this machine
    /// knows. A failure leaves everything as it was. Throws on an empty id or
    /// token.
    void adoptRemoteToken(const QString &serverId, const QByteArray &token);
    /// Records whether `serverId` is there, as its last sync found or a push
    /// since found it gone. The rows stay either way.
    void setRemoteReachable(const QString &serverId, bool reachable);
    /// The artwork `serverId` has that is not cached yet, at most `limit`,
    /// that of titles the server can read first: it answers an offline
    /// title's own artwork only once the drive is back.
    [[nodiscard]] QVector<RemoteArtworkNeed> remoteArtworkNeeds(const QString &serverId,
                                                               int limit);
    /// The ids of `serverId`'s titles that have a story map there, those of
    /// titles the server can read first, less those whose map did not come
    /// (`setRemoteStoryMissed`) and that no catalog page has listed since.
    [[nodiscard]] QStringList remoteStoryTitles(const QString &serverId);
    /// Records that the story map of `serverId`'s title `remoteId` did not
    /// come, until a catalog page lists the title again.
    void setRemoteStoryMissed(const QString &serverId, const QString &remoteId);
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
    /// `adoptRemoteToken`'s writes, in the caller's transaction.
    void recordRemoteToken(const QString &serverId, const QByteArray &token);

    CatalogDatabase m_database;
    QVector<LibraryRoot> m_knownRoots;
    MetadataStore::CacheDirectories m_metadataCache;
    QString m_remoteArtworkDirectory;
};
