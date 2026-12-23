#include "remote/RemoteSync.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QSaveFile>

#include <algorithm>
#include <exception>
#include <utility>

#include "catalog/CatalogStore.hpp"
#include "catalog/LibraryRoot.hpp"
#include "remote/ApiClient.hpp"
#include "support/Logging.hpp"

namespace
{
// The most artwork one sync fetches; the rest comes with the next one.
constexpr int kArtworkPerSync = 400;
constexpr qint64 kArtworkMaxBytes = 20LL * 1024 * 1024;
constexpr qint64 kStoryMaxBytes = 4LL * 1024 * 1024;
// A catalog answer is a whole library at once.
constexpr int kCatalogTimeoutFactor = 4;
constexpr int kWatchStateBatch = 500;
constexpr int kDefaultPushDelayMs = 15'000;
// Something answered at the address, but not with the contract: a tunnel's
// sign-in page, another service, a proxy's error page.
const QString kNotAMediaServer =
    QStringLiteral("The address answers, but not as a media server.");
const QString kCatalogNotStored = QStringLiteral("The server's catalog could not be stored.");

[[nodiscard]] QString safeName(const QString &value)
{
    QString name;
    for (const QChar character : value) {
        name.append(character.isLetterOrNumber() || character == QLatin1Char('-')
                            || character == QLatin1Char('_')
                        ? character
                        : QLatin1Char('_'));
    }
    return name.left(120);
}

/// The file extension an image's first bytes call for; empty when they are
/// not an image this application shows.
[[nodiscard]] QString imageExtension(const QByteArray &bytes)
{
    if (bytes.startsWith("\xFF\xD8\xFF")) {
        return QStringLiteral("jpg");
    }
    if (bytes.startsWith("\x89PNG\r\n\x1A\n")) {
        return QStringLiteral("png");
    }
    if (bytes.size() > 12 && bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WEBP") {
        return QStringLiteral("webp");
    }
    return {};
}

[[nodiscard]] bool writeAtomically(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.write(bytes);
    return file.commit();
}
}

struct RemoteSync::Run
{
    RemoteEndpoint endpoint;
    QVector<LocalProfileRef> profiles;
    remote::Capabilities capabilities;
    bool changed{false};
    bool cancelled{false};
    // Only sends progress recorded since the last push; reports no
    // capabilities.
    bool pushOnly{false};
    // Something answered, but not as a media server (`kNotAMediaServer`):
    // not reachable, and not the network's fault either.
    bool notAMediaServer{false};
    QStringList stories;
    QVector<RemoteArtworkNeed> artwork;
    qsizetype next{0};
    QVector<std::pair<QString, QString>> profilePairs;
    int status{0};
    QString message;
};

RemoteSync::RemoteSync(std::function<CatalogStore &()> store, QString artworkDirectory,
                       QObject *parent)
    : QObject(parent)
    , m_storeAccess(std::move(store))
    , m_artworkDirectory(std::move(artworkDirectory))
    , m_network(std::make_unique<QNetworkAccessManager>())
{
    m_pushTimer.setSingleShot(true);
    m_pushTimer.setInterval(kDefaultPushDelayMs);
    connect(&m_pushTimer, &QTimer::timeout, this, [this] {
        const QSet<QString> pending = std::exchange(m_pushPending, {});
        for (const QString &serverId : pending) {
            push(serverId);
        }
    });
}

RemoteSync::~RemoteSync()
{
    for (const auto &run : std::as_const(m_runs)) {
        run->cancelled = true;
    }
}

void RemoteSync::setTimeoutsForTest(int requestMs, int pushDelayMs)
{
    m_timeoutMs = requestMs;
    m_pushTimer.setInterval(pushDelayMs);
}

QString RemoteSync::storyMapPath(const QString &artworkDirectory, const QString &serverId,
                                 const QString &remoteId)
{
    return QDir(artworkDirectory)
        .filePath(QStringLiteral("%1/story-%2.json").arg(safeName(serverId), safeName(remoteId)));
}

void RemoteSync::sync(const RemoteEndpoint &endpoint, const QVector<LocalProfileRef> &profiles)
{
    if (endpoint.serverId.isEmpty() || !endpoint.baseUrl.isValid()) {
        return;
    }
    // A run under the token before, and the profiles it matched, are that
    // token's: this one starts over.
    if (const auto known = m_endpoints.constFind(endpoint.serverId);
        known != m_endpoints.cend() && known->token != endpoint.token) {
        forget(endpoint.serverId);
    }
    m_endpoints.insert(endpoint.serverId, endpoint);
    if (m_runs.contains(endpoint.serverId)) {
        m_queued.insert(endpoint.serverId, {endpoint, profiles});
        return;
    }
    auto run = std::make_shared<Run>();
    run->endpoint = endpoint;
    run->profiles = profiles;
    m_runs.insert(endpoint.serverId, run);
    step(run);
}

void RemoteSync::syncServers(const QVector<RemoteEndpoint> &endpoints,
                             const QVector<LocalProfileRef> &profiles)
{
    // Every server with anything running, queued or pushed has an endpoint.
    for (const QString &serverId : m_endpoints.keys()) {
        if (std::none_of(endpoints.cbegin(), endpoints.cend(),
                         [&serverId](const RemoteEndpoint &listed) {
                             return listed.serverId == serverId;
                         })) {
            forget(serverId);
        }
    }
    for (const RemoteEndpoint &endpoint : endpoints) {
        sync(endpoint, profiles);
    }
}

void RemoteSync::forget(const QString &serverId)
{
    if (const auto run = m_runs.take(serverId)) {
        run->cancelled = true;
    }
    m_queued.remove(serverId);
    m_endpoints.remove(serverId);
    m_profileMatches.remove(serverId);
    m_pushedUntil.remove(serverId);
    m_pushPending.remove(serverId);
}

void RemoteSync::step(const std::shared_ptr<Run> &run)
{
    remote::send(*m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = remote::apiUrl(run->endpoint.baseUrl,
                                                       QStringLiteral("capabilities")),
                                 .token = run->endpoint.token,
                                 .timeoutMs = m_timeoutMs},
                 [this, run](const remote::Reply &reply) {
                     if (run->cancelled) {
                         return;
                     }
                     const std::optional<remote::Capabilities> capabilities =
                         capabilitiesIn(run, reply);
                     if (!capabilities) {
                         return;
                     }
                     run->capabilities = *capabilities;
                     fetchCatalog(run);
                 });
}

std::optional<remote::Capabilities> RemoteSync::capabilitiesIn(const std::shared_ptr<Run> &run,
                                                               const remote::Reply &reply)
{
    if (!reply.ok()) {
        finish(run, !reply.networkError, reply.status, reply.error);
        return std::nullopt;
    }
    std::optional<remote::Capabilities> capabilities = remote::parseCapabilities(reply.json());
    if (!capabilities) {
        run->notAMediaServer = true;
        finish(run, false, 0, kNotAMediaServer);
    }
    return capabilities;
}

void RemoteSync::fetchCatalog(const std::shared_ptr<Run> &run)
{
    // The cursor, and the clears that decide what the server's watch state
    // means here, belong to a token: no catalog or watch state is read, and
    // no progress is sent, under one the catalog does not hold the server's
    // state for. The next sync tries again.
    try {
        m_storeAccess().adoptRemoteToken(run->endpoint.serverId, run->endpoint.token);
    } catch (const std::exception &error) {
        qCWarning(logRemote) << "media server token not recorded:" << error.what();
        finish(run, true, 0, kCatalogNotStored);
        return;
    }
    QString cursor;
    try {
        cursor = m_storeAccess().remoteCursor(run->endpoint.serverId);
    } catch (const std::exception &error) {
        qCWarning(logRemote) << "catalog cursor not read:" << error.what();
    }
    const QString path = cursor.isEmpty()
        ? QStringLiteral("catalog")
        : QStringLiteral("catalog?cursor=") + remote::segment(cursor);
    remote::send(*m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = remote::apiUrl(run->endpoint.baseUrl, path),
                                 .token = run->endpoint.token,
                                 .timeoutMs = m_timeoutMs * kCatalogTimeoutFactor},
                 [this, run](const remote::Reply &reply) {
                     if (run->cancelled) {
                         return;
                     }
                     if (reply.status == 503) {
                         // Still scanning: the titles kept from the last sync
                         // stay, and watch state can still move.
                         run->message = reply.error;
                         syncWatchState(run);
                         return;
                     }
                     if (!reply.ok()) {
                         finish(run, !reply.networkError, reply.status, reply.error);
                         return;
                     }
                     // Only a whole catalog changes rows: an answer that is
                     // not one ends the sync and leaves every title and its
                     // progress as they were.
                     const std::optional<RemoteCatalogPage> parsed =
                         remote::parseCatalog(reply.json());
                     if (!parsed) {
                         run->notAMediaServer = true;
                         finish(run, false, 0, kNotAMediaServer);
                         return;
                     }
                     const RemoteCatalogPage &page = *parsed;
                     try {
                         if (m_storeAccess().applyRemoteCatalog(run->endpoint.serverId, page)) {
                             run->changed = true;
                         }
                     } catch (const std::exception &error) {
                         qCWarning(logRemote) << "media server catalog not stored:" << error.what();
                         finish(run, true, 0, kCatalogNotStored);
                         return;
                     }
                     // The story maps of this page's titles that the cache
                     // lacks, in the page's order, then every other one the
                     // catalog lists, so the maps a stopped sync did not get
                     // come with this one; less those that did not come and
                     // wait for their titles to be listed again. A map left
                     // behind that cannot come then never holds back the
                     // page's own.
                     const auto wanted = [this, &run](const QString &remoteId) {
                         return !remoteId.isEmpty() && !run->stories.contains(remoteId)
                             && !QFileInfo::exists(storyMapPath(m_artworkDirectory,
                                                                run->endpoint.serverId, remoteId));
                     };
                     for (const RemoteTitle &title : page.titles) {
                         if (title.story && wanted(title.remoteId)) {
                             run->stories.push_back(title.remoteId);
                         }
                     }
                     try {
                         for (const QString &remoteId :
                              m_storeAccess().remoteStoryTitles(run->endpoint.serverId)) {
                             if (wanted(remoteId)) {
                                 run->stories.push_back(remoteId);
                             }
                         }
                     } catch (const std::exception &error) {
                         qCWarning(logRemote) << "story list not read:" << error.what();
                     }
                     run->next = 0;
                     fetchStories(run);
                 });
}

void RemoteSync::fetchStories(const std::shared_ptr<Run> &run)
{
    if (run->next >= run->stories.size()) {
        try {
            run->artwork = m_storeAccess().remoteArtworkNeeds(run->endpoint.serverId, kArtworkPerSync);
        } catch (const std::exception &error) {
            qCWarning(logRemote) << "artwork list not read:" << error.what();
            run->artwork.clear();
        }
        run->next = 0;
        fetchArtwork(run);
        return;
    }
    const QString remoteId = run->stories.at(run->next++);
    remote::send(*m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = remote::apiUrl(run->endpoint.baseUrl,
                                                       QStringLiteral("story/")
                                                           + remote::segment(remoteId)),
                                 .token = run->endpoint.token,
                                 .timeoutMs = m_timeoutMs,
                                 .maxBytes = kStoryMaxBytes},
                 [this, run, remoteId](const remote::Reply &reply) {
                     if (run->cancelled) {
                         return;
                     }
                     if (reply.ok() && QJsonDocument::fromJson(reply.body).isObject()
                         && writeAtomically(storyMapPath(m_artworkDirectory,
                                                         run->endpoint.serverId, remoteId),
                                            reply.body)) {
                         run->changed = true;
                         fetchStories(run);
                         return;
                     }
                     if (reply.networkError) {
                         checkServerAfterStory(run, remoteId);
                         return;
                     }
                     // The server answered without the map, or it could not
                     // be kept here.
                     markStoryMissed(run, remoteId);
                     fetchStories(run);
                 });
}

void RemoteSync::checkServerAfterStory(const std::shared_ptr<Run> &run, const QString &remoteId)
{
    // The server may have gone away. If its capabilities do not come, the
    // sync ends there, as it would at its start, and marks nothing, so the
    // next sync asks for the map again. If they come, the map cannot come:
    // it is marked, and the sync asks for no more maps this time, since each
    // could take as long, and goes on.
    remote::send(*m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = remote::apiUrl(run->endpoint.baseUrl,
                                                       QStringLiteral("capabilities")),
                                 .token = run->endpoint.token,
                                 .timeoutMs = m_timeoutMs},
                 [this, run, remoteId](const remote::Reply &reply) {
                     if (run->cancelled || !capabilitiesIn(run, reply)) {
                         return;
                     }
                     markStoryMissed(run, remoteId);
                     run->next = run->stories.size();
                     fetchStories(run);
                 });
}

void RemoteSync::markStoryMissed(const std::shared_ptr<Run> &run, const QString &remoteId)
{
    // It waits until a catalog page lists its title again, so a server that
    // sends deltas is not asked for it at every sync.
    try {
        m_storeAccess().setRemoteStoryMissed(run->endpoint.serverId, remoteId);
    } catch (const std::exception &error) {
        qCWarning(logRemote) << "missing story map not recorded:" << error.what();
    }
}

void RemoteSync::fetchArtwork(const std::shared_ptr<Run> &run)
{
    if (run->next >= run->artwork.size()) {
        syncWatchState(run);
        return;
    }
    const RemoteArtworkNeed need = run->artwork.at(run->next++);
    remote::send(
        *m_network, this,
        remote::Request{.verb = "GET",
                        .url = remote::apiUrl(run->endpoint.baseUrl,
                                              QStringLiteral("artwork/%1/%2")
                                                  .arg(remote::segment(need.remoteId), need.kind)),
                        .token = run->endpoint.token,
                        .timeoutMs = m_timeoutMs,
                        .maxBytes = kArtworkMaxBytes},
        [this, run, need](const remote::Reply &reply) {
            if (run->cancelled) {
                return;
            }
            if (reply.networkError) {
                finish(run, false, 0, reply.error);
                return;
            }
            const QString extension = reply.ok() ? imageExtension(reply.body) : QString();
            if (!extension.isEmpty()) {
                const QString relative = QStringLiteral("%1/%2-%3.%4")
                                             .arg(safeName(run->endpoint.serverId),
                                                  safeName(need.remoteId), need.kind, extension);
                if (writeAtomically(QDir(m_artworkDirectory).filePath(relative), reply.body)) {
                    try {
                        m_storeAccess().setRemoteArtwork(need.mediaId, need.kind, relative);
                        run->changed = true;
                    } catch (const std::exception &error) {
                        qCWarning(logRemote) << "artwork not recorded:" << error.what();
                    }
                }
            }
            fetchArtwork(run);
        });
}

void RemoteSync::syncWatchState(const std::shared_ptr<Run> &run)
{
    if (run->profiles.isEmpty()) {
        finish(run, true, run->status, run->message);
        return;
    }
    remote::send(
        *m_network, this,
        remote::Request{.verb = "GET",
                        .url = remote::apiUrl(run->endpoint.baseUrl, QStringLiteral("profiles")),
                        .token = run->endpoint.token,
                        .timeoutMs = m_timeoutMs},
        [this, run](const remote::Reply &reply) {
            if (run->cancelled) {
                return;
            }
            if (!reply.ok()) {
                finish(run, !reply.networkError, reply.status, reply.error);
                return;
            }
            const QVector<remote::Profile> serverProfiles = remote::parseProfiles(reply.json());
            QHash<QString, QString> matches;
            run->profilePairs.clear();
            for (const LocalProfileRef &local : std::as_const(run->profiles)) {
                const QString match = remote::matchProfile(local.id, local.name, serverProfiles);
                if (!match.isEmpty()) {
                    matches.insert(local.id, match);
                    run->profilePairs.push_back({local.id, match});
                }
            }
            m_profileMatches.insert(run->endpoint.serverId, matches);
            run->next = 0;
            pushProfiles(run, true);
        });
}

void RemoteSync::pushProfiles(const std::shared_ptr<Run> &run, bool everything)
{
    // Each matched profile: read the server's state into the catalog, then
    // send the catalog's back. Both merge by `updated_at`, so the newer
    // write wins on both sides whichever order devices sync in.
    if (run->next >= run->profilePairs.size()) {
        finish(run, true, run->status, run->message);
        return;
    }
    const auto [localId, remoteId] = run->profilePairs.at(run->next++);
    const QString serverId = run->endpoint.serverId;
    const QUrl stateUrl = remote::apiUrl(
        run->endpoint.baseUrl,
        QStringLiteral("profiles/%1/watch-state").arg(remote::segment(remoteId)));

    const auto sendLocal = [this, run, localId, remoteId, serverId, stateUrl, everything] {
        QVector<remote::WatchEntry> entries;
        try {
            const QHash<QString, QString> ids = m_storeAccess().remoteMediaIds(serverId);
            QHash<QString, QString> remoteFor;
            for (auto it = ids.constBegin(); it != ids.constEnd(); ++it) {
                remoteFor.insert(it.value(), it.key());
            }
            const QDateTime since = everything ? QDateTime()
                                               : m_pushedUntil.value(serverId).value(localId);
            for (const CatalogStore::WatchProgressRow &row : m_storeAccess().watchProgress(localId)) {
                const QString title = remoteFor.value(row.mediaId);
                if (title.isEmpty() || (since.isValid() && row.updatedAt <= since)) {
                    continue;
                }
                entries.push_back(remote::WatchEntry{.remoteId = title,
                                                     .positionMs = row.positionMs,
                                                     .durationMs = row.durationMs,
                                                     .watched = row.completed,
                                                     .updatedAt = row.updatedAt});
            }
        } catch (const std::exception &error) {
            qCWarning(logRemote) << "watch state not read for sending:" << error.what();
        }
        pushEntries(run, localId, remoteId, stateUrl, std::move(entries), everything);
    };

    if (!everything) {
        sendLocal();
        return;
    }
    remote::send(*m_network, this,
                 remote::Request{.verb = "GET",
                                 .url = stateUrl,
                                 .token = run->endpoint.token,
                                 .profileId = remoteId,
                                 .timeoutMs = m_timeoutMs},
                 [this, run, localId, serverId, sendLocal](const remote::Reply &reply) {
                     if (run->cancelled) {
                         return;
                     }
                     if (reply.networkError) {
                         finish(run, false, 0, reply.error);
                         return;
                     }
                     if (reply.ok()) {
                         try {
                             const QHash<QString, QString> ids = m_storeAccess().remoteMediaIds(serverId);
                             for (const remote::WatchEntry &entry :
                                  remote::parseWatchState(reply.json())) {
                                 const QString mediaId = ids.value(entry.remoteId);
                                 if (mediaId.isEmpty()) {
                                     continue;
                                 }
                                 // A watched title resumes from its beginning,
                                 // which the catalog stores as position zero.
                                 const bool merged = m_storeAccess().mergeWatchProgress(
                                     localId,
                                     CatalogStore::WatchProgressRow{
                                         .mediaId = mediaId,
                                         .positionMs = entry.watched ? 0 : entry.positionMs,
                                         .durationMs = entry.durationMs,
                                         .completed = entry.watched,
                                         .updatedAt = entry.updatedAt});
                                 run->changed = run->changed || merged;
                             }
                         } catch (const std::exception &error) {
                             qCWarning(logRemote) << "server watch state not merged:"
                                                  << error.what();
                         }
                     }
                     sendLocal();
                 });
}

void RemoteSync::pushEntries(const std::shared_ptr<Run> &run, const QString &localId,
                             const QString &remoteId, const QUrl &stateUrl,
                             QVector<remote::WatchEntry> entries, bool everything)
{
    if (entries.isEmpty()) {
        pushProfiles(run, everything);
        return;
    }
    // Oldest first, so what was sent is always everything up to a time:
    // that time is where the next push starts.
    std::stable_sort(entries.begin(), entries.end(),
                     [](const remote::WatchEntry &left, const remote::WatchEntry &right) {
                         return left.updatedAt < right.updatedAt;
                     });
    const QVector<remote::WatchEntry> batch = entries.mid(0, kWatchStateBatch);
    QVector<remote::WatchEntry> rest = entries.mid(kWatchStateBatch);
    // A row left for the next batch at the same time as this batch's last
    // keeps the mark where it was until that batch is through too.
    const QDateTime sentUntil = rest.isEmpty() || rest.first().updatedAt > batch.last().updatedAt
        ? batch.last().updatedAt
        : QDateTime();
    const QString serverId = run->endpoint.serverId;
    remote::send(*m_network, this,
                 remote::Request{.verb = "PUT",
                                 .url = stateUrl,
                                 .token = run->endpoint.token,
                                 .body = QJsonDocument(remote::watchStateBody(batch))
                                             .toJson(QJsonDocument::Compact),
                                 .profileId = remoteId,
                                 .timeoutMs = m_timeoutMs},
                 [this, run, localId, remoteId, serverId, stateUrl, sentUntil, everything,
                  rest = std::move(rest)](const remote::Reply &reply) mutable {
                     if (run->cancelled) {
                         return;
                     }
                     if (reply.networkError) {
                         finish(run, false, 0, reply.error);
                         return;
                     }
                     if (!reply.ok()) {
                         // Refused: the rest would be too; the next push
                         // tries again from the same mark.
                         pushProfiles(run, everything);
                         return;
                     }
                     if (sentUntil.isValid()) {
                         QDateTime &mark = m_pushedUntil[serverId][localId];
                         if (!mark.isValid() || sentUntil > mark) {
                             mark = sentUntil;
                         }
                     }
                     pushEntries(run, localId, remoteId, stateUrl, std::move(rest), everything);
                 });
}

void RemoteSync::finish(const std::shared_ptr<Run> &run, bool reachable, int status,
                        const QString &message)
{
    if (run->cancelled) {
        return;
    }
    const QString serverId = run->endpoint.serverId;
    m_runs.remove(serverId);
    // A push asks nothing that would say the server is there, and one the
    // server refuses ends as an accepted one does: only a network error is
    // news, so the last sync's word stands otherwise.
    if (!run->pushOnly || !reachable) {
        try {
            // A redirect is not the server's answer either: the client
            // follows none, so nothing past it was read.
            m_storeAccess().setRemoteReachable(serverId, reachable && status < 300);
        } catch (const std::exception &error) {
            qCWarning(logRemote) << "server state not recorded:" << error.what();
        }
    }
    if (run->changed) {
        emit catalogChanged(serverId);
    }
    if (run->pushOnly) {
        if (m_queued.contains(serverId)) {
            const auto [endpoint, profiles] = m_queued.take(serverId);
            sync(endpoint, profiles);
        }
        return;
    }
    qCInfo(logRemote) << "media server sync ended reachable=" << reachable << "status=" << status;
    emit syncFinished(serverId,
                      QVariantMap{{QStringLiteral("reachable"), reachable},
                                  {QStringLiteral("status"), status},
                                  {QStringLiteral("message"), message},
                                  {QStringLiteral("notAMediaServer"), run->notAMediaServer},
                                  {QStringLiteral("kind"), run->capabilities.kind},
                                  {QStringLiteral("name"), run->capabilities.name},
                                  {QStringLiteral("cloudLibrary"), run->capabilities.cloudLibrary},
                                  {QStringLiteral("restricted"), run->capabilities.restricted}});
    if (m_queued.contains(serverId)) {
        const auto [endpoint, profiles] = m_queued.take(serverId);
        sync(endpoint, profiles);
    }
}

void RemoteSync::schedulePush(const QString &serverId)
{
    if (serverId.isEmpty()) {
        return;
    }
    m_pushPending.insert(serverId);
    if (!m_pushTimer.isActive()) {
        m_pushTimer.start();
    }
}

void RemoteSync::push(const QString &serverId)
{
    // A sync running now sends everything when it reaches watch state.
    if (m_runs.contains(serverId) || !m_endpoints.contains(serverId)) {
        return;
    }
    const QHash<QString, QString> matches = m_profileMatches.value(serverId);
    if (matches.isEmpty()) {
        return;
    }
    auto run = std::make_shared<Run>();
    run->endpoint = m_endpoints.value(serverId);
    run->pushOnly = true;
    for (auto it = matches.constBegin(); it != matches.constEnd(); ++it) {
        run->profilePairs.push_back({it.key(), it.value()});
    }
    // A push is a run of its own: a sync asked for meanwhile waits behind it,
    // and `finish` records a network error it meets.
    m_runs.insert(serverId, run);
    pushProfiles(run, false);
}
