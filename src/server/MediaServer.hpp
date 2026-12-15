#pragma once

#include <QDateTime>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <memory>
#include <optional>

#include "catalog/LibraryRoot.hpp"
#include "catalog/MediaItem.hpp"
#include "server/DeviceAuth.hpp"
#include "server/HttpServer.hpp"
#include "server/MediaLibrary.hpp"

class CatalogStore;
class CatalogWorker;
class ProfileStore;

namespace server
{

class MediaTools;

struct ServerOptions
{
    /// What capabilities call the server; the host name when empty.
    QString name;
    LibraryRootPaths roots;
    /// A directory to serve the web client from instead of the copy built
    /// into the binary, for working on it without rebuilding.
    QString webRoot;
    /// Program paths, empty to look them up on PATH; "none" turns one off.
    QString ffmpeg;
    QString ffprobe;
    int rescanMinutes{15};
    int hlsIdleTimeoutMs{45'000};
};

/// Marquee's standalone media server: the local library over the shared
/// `/api/v1` contract (docs/MEDIA_API_V1.md), and the web client.
///
/// It reuses the desktop's own pieces: the catalog worker scans the
/// configured roots on its thread, profiles come from `profiles.json`, watch
/// progress lives in the same catalog rows the desktop reads, and the Kids
/// rule is `content_policy::allows`. Nothing it answers holds a filesystem
/// path; titles are named by `MediaLibrary`'s path-free ids.
class MediaServer final : public QObject
{
    Q_OBJECT

public:
    explicit MediaServer(ServerOptions options, QObject *parent = nullptr);
    ~MediaServer() override;

    /// Migrates the catalog, starts the first scan and listens.
    bool start(const QHostAddress &address, quint16 port);
    [[nodiscard]] quint16 port() const;
    [[nodiscard]] QString errorString() const { return m_error; }

    [[nodiscard]] DeviceAuth &auth() { return *m_auth; }
    /// Where paired devices are kept under the data root, for the device
    /// commands that run beside a live server.
    [[nodiscard]] static QString devicesDirectory();
    [[nodiscard]] const MediaLibrary &library() const { return m_library; }
    [[nodiscard]] MediaTools &tools() { return *m_tools; }
    /// Scans every root again now.
    void rescan();

signals:
    /// A pairing was opened by a device that has no token: the code is for
    /// the person at the server to read out. Never logged.
    void pairingCodeIssued(QString code, QString deviceName, QString scope);
    /// A projection reached the API.
    void libraryUpdated();

private:
    struct Caller
    {
        std::optional<Device> device;
        std::optional<DeviceAuth::Ticket> ticket;
        [[nodiscard]] bool authenticated() const { return device.has_value(); }
        [[nodiscard]] Scope scope() const
        {
            if (device) {
                return device->scope;
            }
            return ticket ? ticket->scope : Scope::Kids;
        }
    };

    void handle(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange);
    void route(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange);
    void respond(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                 HttpResponse response);

    HttpResponse capabilities(const Caller &caller) const;
    HttpResponse pairStart(const HttpRequest &request, const Caller &caller);
    HttpResponse pairClaim(const HttpRequest &request);
    HttpResponse catalog(const HttpRequest &request, int maturity) const;
    HttpResponse artwork(const HttpRequest &request, const QString &id, const QString &kind,
                         int maturity) const;
    HttpResponse subtitleList(const LibraryTitle &title) const;
    void subtitleFile(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                      const LibraryTitle &title, const QString &file);
    HttpResponse story(const LibraryTitle &title) const;
    HttpResponse ticket(const Caller &caller, const LibraryTitle &title) const;
    void fmp4Stream(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                    const Caller &caller, const LibraryTitle &title);
    void hlsMaster(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                   const Caller &caller, const LibraryTitle &title);
    HttpResponse hlsFile(const HttpRequest &request, const LibraryTitle &title,
                         const QString &session, const QString &file) const;
    HttpResponse profiles(const Caller &caller);
    HttpResponse watchState(const HttpRequest &request, const QString &profileId, int maturity);
    HttpResponse mergeWatchState(const HttpRequest &request, const QString &profileId, int maturity);
    HttpResponse staticFile(const HttpRequest &request) const;

    /// The maturity a request is served at: its device's scope narrowed by
    /// the profile it names (`X-Marquee-Profile`). Null with `error` set when
    /// the profile is unknown or out of a Kids device's reach.
    std::optional<int> viewerMaturity(const HttpRequest &request, const Caller &caller,
                                      HttpResponse *error);
    ProfileStore &profileStore();
    CatalogStore &catalogStore();
    void applyProjection(const QVector<MediaItem> &items);

    ServerOptions m_options;
    QString m_error;
    std::unique_ptr<HttpServer> m_http;
    std::unique_ptr<DeviceAuth> m_auth;
    MediaLibrary m_library;
    MediaTools *m_tools{nullptr};
    QThread m_catalogThread;
    CatalogWorker *m_worker{nullptr};
    std::unique_ptr<CatalogStore> m_catalog;
    std::unique_ptr<ProfileStore> m_profiles;
    QDateTime m_profilesModified;
    QStringList m_unavailableRootIds;
    QTimer m_rescan;
    QTimer m_revocations;
    QByteArray m_storyMap;
};

} // namespace server
