#pragma once

#include <QByteArray>
#include <QHash>
#include <QMetaType>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <memory>

#include "remote/MediaApi.hpp"

class CatalogStore;
class QNetworkAccessManager;

/// What the catalog worker needs to reach one enabled, paired media server.
/// The token stays in memory; it is never written anywhere by this side.
struct RemoteEndpoint
{
    QString serverId;
    QUrl baseUrl;
    QByteArray token;

    bool operator==(const RemoteEndpoint &) const = default;
};
Q_DECLARE_METATYPE(RemoteEndpoint)
Q_DECLARE_METATYPE(QVector<RemoteEndpoint>)

/// A profile of this machine, for matching it to a server's profile.
struct LocalProfileRef
{
    QString id;
    QString name;

    bool operator==(const LocalProfileRef &) const = default;
};
Q_DECLARE_METATYPE(LocalProfileRef)
Q_DECLARE_METATYPE(QVector<LocalProfileRef>)

/// Brings media servers' catalogs, artwork, story maps and watch state into
/// the catalog, and this machine's watch state back to them. It lives on the
/// catalog worker's thread and writes through that thread's `CatalogStore`;
/// every network wait is asynchronous, so a slow or dead server holds up
/// neither the GUI nor the worker's other work, and costs at most the
/// request timeouts.
///
/// A server that cannot be reached, or answers with an error, changes no
/// row: the titles, their artwork and every profile's progress stay as the
/// last sync left them.
class RemoteSync final : public QObject
{
    Q_OBJECT

public:
    /// `store` hands out the catalog store of the thread this object lives
    /// on; it is asked again for each write, because the worker replaces its
    /// store after a failed statement.
    RemoteSync(std::function<CatalogStore &()> store, QString artworkDirectory,
               QObject *parent = nullptr);
    ~RemoteSync() override;

    /// Starts a sync of `endpoint`: capabilities, catalog (the delta since
    /// the last one), story maps, missing artwork, then watch state both
    /// ways for every profile in `profiles` that matches a server profile. A
    /// sync asked for while one of the same server runs follows it.
    void sync(const RemoteEndpoint &endpoint, const QVector<LocalProfileRef> &profiles);
    /// Sends the progress recorded since the last push for `serverId`'s
    /// titles, a little later, so the ten-second recordings of a film
    /// become one request.
    void schedulePush(const QString &serverId);
    /// Stops every request and forgets `serverId`.
    void forget(const QString &serverId);

    /// Request timeouts, shortened by tests.
    void setTimeoutsForTest(int requestMs, int pushDelayMs);

    /// Where a title's story map is cached once synced.
    [[nodiscard]] static QString storyMapPath(const QString &artworkDirectory,
                                              const QString &serverId, const QString &remoteId);

signals:
    /// Rows of `serverId` changed (titles, artwork, progress): the
    /// projection should be read again.
    void catalogChanged(QString serverId);
    /// A sync ended. `result` holds `reachable` (bool), `status` (the HTTP
    /// status of the failing request, 0 for no answer), `message`, and the
    /// capabilities: `kind`, `name`, `cloudLibrary`, `restricted`.
    void syncFinished(QString serverId, QVariantMap result);

private:
    struct Run;
    void step(const std::shared_ptr<Run> &run);
    void fetchCatalog(const std::shared_ptr<Run> &run);
    void fetchStories(const std::shared_ptr<Run> &run);
    void fetchArtwork(const std::shared_ptr<Run> &run);
    void syncWatchState(const std::shared_ptr<Run> &run);
    void pushProfiles(const std::shared_ptr<Run> &run, bool everything);
    /// Sends `entries` (oldest first) to one server profile, a batch per
    /// request, then goes on with the next profile.
    void pushEntries(const std::shared_ptr<Run> &run, const QString &localId,
                     const QString &remoteId, const QUrl &stateUrl,
                     QVector<remote::WatchEntry> entries, bool everything);
    void finish(const std::shared_ptr<Run> &run, bool reachable, int status, const QString &message);
    void push(const QString &serverId);

    std::function<CatalogStore &()> m_storeAccess;
    QString m_artworkDirectory;
    std::unique_ptr<QNetworkAccessManager> m_network;
    QHash<QString, std::shared_ptr<Run>> m_runs;
    // A sync asked for while one ran, kept until that one ends.
    QHash<QString, std::pair<RemoteEndpoint, QVector<LocalProfileRef>>> m_queued;
    // Each server's endpoint and profile matches from its last sync, for
    // pushes between syncs.
    QHash<QString, RemoteEndpoint> m_endpoints;
    QHash<QString, QHash<QString, QString>> m_profileMatches;
    // When each server last received each local profile's progress.
    QHash<QString, QHash<QString, QDateTime>> m_pushedUntil;
    QSet<QString> m_pushPending;
    QTimer m_pushTimer;
    int m_timeoutMs{10'000};
};
