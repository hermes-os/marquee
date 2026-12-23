#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

#include <memory>

#include "catalog/LibraryRoot.hpp"
#include "catalog/MediaItem.hpp"
#include "metadata/MetadataEnrichment.hpp"
#include "remote/RemoteSync.hpp"

class CatalogStore;

/// Runs library scans and catalog writes away from the GUI thread. It is
/// created without a parent and moved to its own thread, so the catalog
/// connection it opens is owned by the thread that queries it.
class CatalogWorker final : public QObject
{
    Q_OBJECT

public:
    /// `metadata` says how TMDB is reached and where its artwork is cached; the
    /// default is the application's own, and tests replace it.
    explicit CatalogWorker(QString catalogPath,
                           MetadataSetup metadata = defaultMetadataSetup());
    ~CatalogWorker() override;

public slots:
    /// Scans both configured lists and publishes the projection they add up
    /// to, carrying the progress `profileId` has recorded. Roots the catalog
    /// already knows keep their identity and their stored rows.
    void refresh(const LibraryRootPaths &rootPaths, const QString &profileId);

    /// Publishes the projection of the roots the last refresh registered, with
    /// the progress of `profileId`, without scanning: what choosing another
    /// profile needs. Before a refresh has registered any root it publishes nothing
    /// and answers `projectionReloadSkipped`.
    void reloadProjection(const QString &profileId);

    /// Stores where `profileId` left `mediaId` so that profile's next viewing
    /// can start there. `sequence` is the recorder's own ordering and is
    /// echoed back unchanged.
    void recordProgress(const QString &profileId,
                        const QString &mediaId,
                        qint64 positionMs,
                        qint64 durationMs,
                        bool completed,
                        quint64 sequence);

    /// `LibraryState.swift:933-939`: forgets `profileId`'s watch progress and
    /// publishes its projection again so every surface drops its resume
    /// points. Other profiles keep theirs. `serverTokens` are the media
    /// servers paired now (`CatalogStore::clearWatchHistory`).
    void clearWatchHistory(const QString &profileId,
                           const QHash<QString, QByteArray> &serverTokens);

    /// Removes every progress row of a profile that no longer exists.
    void deleteProfileProgress(const QString &profileId);
    /// Stops the event loop after work queued before this call has run.
    void shutdown();

    /// The Settings switch changed. Turning it on fills in what is missing
    /// for the roots of the last refresh; turning it off stops a run after its
    /// request in flight.
    void metadataSwitchChanged(bool enabled);

    /// Syncs every endpoint with the catalog (`RemoteSync::syncServers`),
    /// matching `profiles` to the servers' profiles for watch state, and
    /// stops the syncs of every server left out. Returns at once; each server
    /// answers with `remoteSyncFinished`, and a projection is published
    /// again whenever a server's rows changed.
    void syncRemote(const QVector<RemoteEndpoint> &endpoints,
                    const QVector<LocalProfileRef> &profiles);
    /// The viewer removed a media server: its titles, their progress, its
    /// cached artwork and story maps go, and the projection is published
    /// again.
    void forgetRemoteServer(const QString &serverId);

signals:
    void refreshStarted();
    /// The end of a `refresh`, with the profile whose progress it carries and
    /// the configured roots it could not reach (`unavailablePaths`, and the
    /// same roots by catalog identity in `unavailableRootIds`). Their rows are
    /// still in `items`, with their artwork and watch state, but a receiver
    /// must not show or touch their titles while the root is in this set:
    /// reaching a path of a missing drive can block for as long as the
    /// drive's device timeout. Every refresh carries the set, empty included,
    /// so a root that came back leaves the set the receiver keeps.
    void projectionReady(QVector<MediaItem> items, QString profileId,
                         QStringList unavailablePaths, QStringList unavailableRootIds);
    /// A projection that answers no refresh: a profile change or a cleared
    /// history. Kept apart so it never counts as a scan finishing.
    void projectionReloaded(QVector<MediaItem> items, QString profileId);
    void watchProgressRecorded(QString profileId,
                               QString mediaId,
                               qint64 positionMs,
                               qint64 durationMs,
                               quint64 sequence);
    void scanFailed(QString message);
    /// A `reloadProjection` that threw. Apart from `scanFailed` so a failure
    /// of a scan already running is never taken for the reload's.
    void projectionReloadFailed(QString message, QString profileId);
    /// A `reloadProjection` with no registered roots: nothing to project until
    /// the first scan, which answers for itself.
    void projectionReloadSkipped(QString profileId);
    void watchHistoryCleared();
    /// A background TMDB run ended; carries what it did.
    void metadataRunFinished(MetadataEnrichment::Summary summary);
    /// A media server sync ended (`RemoteSync::syncFinished`).
    void remoteSyncFinished(QString serverId, QVariantMap result);

private:
    void startMetadataRun(const LibraryRootPaths &rootPaths);
    void reloadAfterMetadata();
    CatalogStore &store();
    RemoteSync &remoteSync();

    QString m_catalogPath;
    MetadataSetup m_metadataSetup;
    std::unique_ptr<CatalogStore> m_store;
    // Created on the worker's thread by the first run, so the network object
    // inside it belongs to the thread that uses it.
    std::unique_ptr<MetadataEnrichment> m_enrichment;
    LibraryRootPaths m_lastRootPaths;
    QString m_activeProfileId;
    QString m_remoteArtworkDirectory;
    // Made on this worker's thread by the first sync, after the store.
    std::unique_ptr<RemoteSync> m_remote;
    // Gathers a server sync's many small changes (each cached image) into
    // one republished projection.
    QTimer m_remoteReload;
};
