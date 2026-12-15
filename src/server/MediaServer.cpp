#include "server/MediaServer.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

#include "app/AppPaths.hpp"
#include "catalog/CatalogDatabase.hpp"
#include "catalog/CatalogStore.hpp"
#include "catalog/CatalogWorker.hpp"
#include "playback/PlayerController.hpp"
#include "playback/SubtitleDiscovery.hpp"
#include "profiles/ProfileStore.hpp"
#include "server/MediaTools.hpp"
#include "server/ServerLog.hpp"

Q_LOGGING_CATEGORY(logServer, "marquee.server")

namespace server
{
namespace
{
constexpr int kMaxWatchEntries = 1000;
constexpr int kKids = static_cast<int>(ProfileStore::Maturity::Kids);
constexpr int kAdult = static_cast<int>(ProfileStore::Maturity::Adult);

[[nodiscard]] QByteArray compact(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

[[nodiscard]] HttpResponse ok(const QJsonObject &object)
{
    return HttpResponse::json(200, compact(object));
}

[[nodiscard]] HttpResponse notFound()
{
    return HttpResponse::error(404, QStringLiteral("not_found"), QStringLiteral("No such resource."));
}

[[nodiscard]] HttpResponse unauthorized()
{
    HttpResponse response = HttpResponse::error(401, QStringLiteral("unauthorized"),
                                                QStringLiteral("Pair this device first."));
    response.setHeader("WWW-Authenticate", "Bearer realm=\"marquee\"");
    return response;
}

[[nodiscard]] HttpResponse forbidden(const QString &message)
{
    return HttpResponse::error(403, QStringLiteral("forbidden"), message);
}

[[nodiscard]] HttpResponse unavailableSource()
{
    return HttpResponse::error(503, QStringLiteral("source_unavailable"),
                               QStringLiteral("The library folder holding this title is not reachable."));
}

[[nodiscard]] QString maturityName(int level)
{
    switch (level) {
    case 0: return QStringLiteral("kids");
    case 1: return QStringLiteral("family");
    case 2: return QStringLiteral("teen");
    default: return QStringLiteral("adult");
    }
}

[[nodiscard]] QByteArray imageType(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("png")) {
        return "image/png";
    }
    if (suffix == QLatin1String("webp")) {
        return "image/webp";
    }
    if (suffix == QLatin1String("gif")) {
        return "image/gif";
    }
    return "image/jpeg";
}

[[nodiscard]] QByteArray videoType(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("mp4") || suffix == QLatin1String("m4v")) {
        return "video/mp4";
    }
    if (suffix == QLatin1String("webm")) {
        return "video/webm";
    }
    if (suffix == QLatin1String("mov")) {
        return "video/quicktime";
    }
    if (suffix == QLatin1String("mkv")) {
        return "video/x-matroska";
    }
    if (suffix == QLatin1String("ts") || suffix == QLatin1String("m2ts")) {
        return "video/mp2t";
    }
    if (suffix == QLatin1String("avi")) {
        return "video/x-msvideo";
    }
    return "application/octet-stream";
}

[[nodiscard]] QString languageName(const QString &code)
{
    static const QHash<QString, QString> names{
        {QStringLiteral("en"), QStringLiteral("English")},   {QStringLiteral("eng"), QStringLiteral("English")},
        {QStringLiteral("es"), QStringLiteral("Spanish")},   {QStringLiteral("spa"), QStringLiteral("Spanish")},
        {QStringLiteral("fr"), QStringLiteral("French")},    {QStringLiteral("fre"), QStringLiteral("French")},
        {QStringLiteral("fra"), QStringLiteral("French")},   {QStringLiteral("de"), QStringLiteral("German")},
        {QStringLiteral("ger"), QStringLiteral("German")},   {QStringLiteral("deu"), QStringLiteral("German")},
        {QStringLiteral("it"), QStringLiteral("Italian")},   {QStringLiteral("ita"), QStringLiteral("Italian")},
        {QStringLiteral("pt"), QStringLiteral("Portuguese")}, {QStringLiteral("por"), QStringLiteral("Portuguese")},
        {QStringLiteral("ja"), QStringLiteral("Japanese")},  {QStringLiteral("jpn"), QStringLiteral("Japanese")},
        {QStringLiteral("nl"), QStringLiteral("Dutch")},     {QStringLiteral("sv"), QStringLiteral("Swedish")},
        {QStringLiteral("ko"), QStringLiteral("Korean")},    {QStringLiteral("zh"), QStringLiteral("Chinese")},
    };
    return names.value(code);
}

[[nodiscard]] QString findProgram(const QString &configured, const QString &name)
{
    if (configured == QLatin1String("none")) {
        return {};
    }
    if (!configured.isEmpty()) {
        return configured;
    }
    return QStandardPaths::findExecutable(name);
}

[[nodiscard]] QDateTime parseTime(const QString &text)
{
    QDateTime time = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!time.isValid()) {
        time = QDateTime::fromString(text, Qt::ISODate);
    }
    return time.toUTC();
}

[[nodiscard]] MediaTools::EncodeRequest encodeRequest(const QJsonObject &info, const QString &titleId,
                                                      const QString &deviceId, const QString &path,
                                                      int audio, double start)
{
    MediaTools::EncodeRequest encode;
    encode.titleId = titleId;
    encode.deviceId = deviceId;
    encode.path = path;
    encode.audioIndex = audio;
    encode.startSeconds = start;
    // H.264 is sent as it is; anything else is encoded.
    encode.copyVideo = info.value(QLatin1String("video")).toObject().value(QLatin1String("codec")).toString()
        == QLatin1String("h264");
    return encode;
}
} // namespace

MediaServer::MediaServer(ServerOptions options, QObject *parent)
    : QObject(parent)
    , m_options(std::move(options))
{
    qRegisterMetaType<LibraryRootPaths>();
    qRegisterMetaType<QVector<MediaItem>>();
    m_auth = std::make_unique<DeviceAuth>(devicesDirectory());
    m_tools = new MediaTools(findProgram(m_options.ffmpeg, QStringLiteral("ffmpeg")),
                             findProgram(m_options.ffprobe, QStringLiteral("ffprobe")),
                             QDir(AppPaths::cacheDirectory()).filePath(QStringLiteral("hls")), this);
    m_tools->setIdleTimeoutMs(m_options.hlsIdleTimeoutMs);
    m_http = std::make_unique<HttpServer>(
        [this](const HttpRequest &request, std::shared_ptr<HttpExchange> exchange) {
            handle(request, exchange);
        });

    QFile map(QStringLiteral(":/qt/qml/Marquee/resources/interactive/bandersnatch.json"));
    if (map.open(QIODevice::ReadOnly)) {
        m_storyMap = map.readAll();
    }
}

QString MediaServer::devicesDirectory()
{
    return QDir(AppPaths::dataDirectory()).filePath(QStringLiteral("server"));
}

MediaServer::~MediaServer()
{
    m_rescan.stop();
    m_http->close();
    m_tools->stopAll();
    if (m_worker != nullptr) {
        QMetaObject::invokeMethod(m_worker, &CatalogWorker::shutdown, Qt::QueuedConnection);
        m_catalogThread.wait();
    }
}

bool MediaServer::start(const QHostAddress &address, quint16 port)
{
    try {
        AppPaths::ensureDirectories();
        QStringList profileIds;
        if (profileStore().storageError().isEmpty()) {
            for (const Profile &profile : profileStore().profiles()) {
                profileIds.push_back(profile.id);
            }
        }
        CatalogDatabase database(AppPaths::catalogFile());
        database.migrate(profileIds);
    } catch (const std::exception &error) {
        m_error = QString::fromStdString(error.what());
        return false;
    }

    m_worker = new CatalogWorker(AppPaths::catalogFile());
    m_worker->moveToThread(&m_catalogThread);
    connect(&m_catalogThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &CatalogWorker::projectionReady, this,
            [this](const QVector<MediaItem> &items, const QString &, const QStringList &,
                   const QStringList &unavailableRootIds) {
                m_unavailableRootIds = unavailableRootIds;
                applyProjection(items);
            });
    connect(m_worker, &CatalogWorker::projectionReloaded, this,
            [this](const QVector<MediaItem> &items, const QString &) { applyProjection(items); });
    connect(m_worker, &CatalogWorker::scanFailed, this, [](const QString &message) {
        qCWarning(logServer) << "library scan failed:" << message;
    });
    m_catalogThread.setObjectName(QStringLiteral("marquee-server-catalog"));
    m_catalogThread.start();

    if (!m_http->listen(address, port)) {
        m_error = m_http->errorString();
        return false;
    }
    rescan();
    // A device unpaired from the command line (another process) loses its
    // running streams too, not only its next request.
    m_revocations.setInterval(5'000);
    connect(&m_revocations, &QTimer::timeout, this, [this] {
        for (const QString &deviceId : m_tools->activeDevices()) {
            if (!m_auth->device(deviceId)) {
                qCInfo(logServer) << "server: device" << deviceId << "was unpaired; its streams stop";
                m_tools->stopDevice(deviceId);
            }
        }
    });
    m_revocations.start();
    if (m_options.rescanMinutes > 0) {
        m_rescan.setInterval(m_options.rescanMinutes * 60 * 1000);
        connect(&m_rescan, &QTimer::timeout, this, &MediaServer::rescan);
        m_rescan.start();
    }
    return true;
}

quint16 MediaServer::port() const
{
    return m_http->port();
}

void MediaServer::rescan()
{
    if (m_worker == nullptr) {
        return;
    }
    const LibraryRootPaths roots = m_options.roots;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, roots] { worker->refresh(roots, QString()); },
                              Qt::QueuedConnection);
}

void MediaServer::applyProjection(const QVector<MediaItem> &items)
{
    m_library.replace(items, m_unavailableRootIds);
    emit libraryUpdated();
}

ProfileStore &MediaServer::profileStore()
{
    // The desktop app may edit profiles while the server runs; a changed file
    // is read again.
    const QFileInfo file(AppPaths::profilesFile());
    const QDateTime modified = file.exists() ? file.lastModified() : QDateTime();
    if (!m_profiles || modified != m_profilesModified) {
        m_profiles = std::make_unique<ProfileStore>(AppPaths::profilesFile());
        m_profilesModified = QFileInfo(AppPaths::profilesFile()).lastModified();
    }
    return *m_profiles;
}

CatalogStore &MediaServer::catalogStore()
{
    if (!m_catalog) {
        m_catalog = std::make_unique<CatalogStore>(AppPaths::catalogFile());
    }
    return *m_catalog;
}

void MediaServer::handle(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange)
{
    try {
        route(request, exchange);
    } catch (const std::exception &error) {
        // A catalog connection in an unknown state is not reused.
        m_catalog.reset();
        qCWarning(logServer) << request.method << request.path << "failed:" << error.what();
        respond(request, exchange,
                HttpResponse::error(500, QStringLiteral("internal"), QStringLiteral("The server failed.")));
    }
}

void MediaServer::respond(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                          HttpResponse response)
{
    // Bearer tokens, not cookies, carry authority here, so any origin may
    // call: the web client served by one server talks to the others.
    response.setHeader("Access-Control-Allow-Origin", "*");
    response.setHeader("Access-Control-Expose-Headers",
                       "Content-Range, Content-Length, Accept-Ranges, ETag, Retry-After");
    response.setHeader("X-Content-Type-Options", "nosniff");
    response.setHeader("Referrer-Policy", "no-referrer");
    // The path only: a query may hold a stream ticket.
    qCDebug(logServer) << request.method << request.path << response.status;
    exchange->respond(std::move(response));
}

void MediaServer::route(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange)
{
    const auto reply = [&](HttpResponse response) { respond(request, exchange, std::move(response)); };
    const QStringList parts = request.path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    const bool api = parts.size() >= 2 && parts.at(0) == QLatin1String("api")
        && parts.at(1) == QLatin1String("v1");
    const QByteArray &method = request.method;

    if (method == "OPTIONS") {
        HttpResponse preflight;
        preflight.status = 204;
        preflight.setHeader("Access-Control-Allow-Methods", "GET, HEAD, POST, PUT, DELETE, OPTIONS");
        preflight.setHeader("Access-Control-Allow-Headers",
                            "Authorization, Content-Type, Range, X-Marquee-Profile");
        preflight.setHeader("Access-Control-Allow-Private-Network", "true");
        preflight.setHeader("Access-Control-Max-Age", "600");
        reply(preflight);
        return;
    }
    if (!api) {
        if (method != "GET" && method != "HEAD") {
            reply(HttpResponse::error(405, QStringLiteral("method_not_allowed"), QStringLiteral("Read only.")));
            return;
        }
        reply(staticFile(request));
        return;
    }

    const QStringList rest = parts.mid(2);
    const QString head = rest.value(0);
    if (head == QLatin1String("health") && rest.size() == 1) {
        reply(ok({{QStringLiteral("status"), QStringLiteral("ok")},
                  {QStringLiteral("server"), QStringLiteral("marquee-server")},
                  {QStringLiteral("api"), 1},
                  {QStringLiteral("version"), QCoreApplication::applicationVersion()}}));
        return;
    }

    Caller caller;
    caller.device = m_auth->authenticate(request.header("authorization"));
    if (!caller.device && request.query.hasQueryItem(QStringLiteral("ticket"))) {
        caller.ticket = m_auth->verifyTicket(request.query.queryItemValue(QStringLiteral("ticket")),
                                             QDateTime::currentDateTimeUtc());
    }

    if (head == QLatin1String("pair") && rest.size() == 2 && method == "POST") {
        if (rest.at(1) == QLatin1String("start")) {
            reply(pairStart(request, caller));
            return;
        }
        if (rest.at(1) == QLatin1String("claim")) {
            reply(pairClaim(request));
            return;
        }
    }

    // A ticket opens only its own title's stream, subtitles and artwork.
    const bool ticketRoute = (head == QLatin1String("stream") || head == QLatin1String("subtitles")
                              || head == QLatin1String("artwork"))
        && rest.size() >= 2;
    if (!caller.authenticated()) {
        if (!(ticketRoute && caller.ticket && caller.ticket->titleId == rest.at(1))) {
            reply(unauthorized());
            return;
        }
    }

    HttpResponse error;
    const std::optional<int> maturity = viewerMaturity(request, caller, &error);
    if (!maturity) {
        reply(error);
        return;
    }

    if (head == QLatin1String("capabilities") && rest.size() == 1) {
        reply(capabilities(caller));
        return;
    }
    if (head == QLatin1String("catalog") && rest.size() == 1 && method == "GET") {
        reply(catalog(request, *maturity));
        return;
    }
    if (head == QLatin1String("artwork") && rest.size() == 3 && method == "GET") {
        reply(artwork(request, rest.at(1), rest.at(2), *maturity));
        return;
    }
    if (head == QLatin1String("profiles") && caller.authenticated()) {
        if (rest.size() == 1 && method == "GET") {
            reply(profiles(caller));
            return;
        }
        if (rest.size() == 3 && rest.at(2) == QLatin1String("watch-state")) {
            const QString profileId = rest.at(1);
            const std::optional<Profile> profile = profileStore().profile(profileId);
            if (!profile) {
                reply(notFound());
                return;
            }
            if (caller.scope() == Scope::Kids && profile->maturityLevel > kKids) {
                reply(forbidden(QStringLiteral("This device may only reach Kids profiles.")));
                return;
            }
            const int level = std::min(caller.scope() == Scope::Kids ? kKids : kAdult,
                                       profile->maturityLevel);
            if (method == "GET") {
                reply(watchState(request, profileId, level));
                return;
            }
            if (method == "PUT") {
                reply(mergeWatchState(request, profileId, level));
                return;
            }
        }
    }
    if (head == QLatin1String("cloud") && caller.authenticated()) {
        if (caller.scope() == Scope::Kids) {
            reply(forbidden(QStringLiteral("Kids devices cannot reach the cloud library.")));
            return;
        }
        reply(HttpResponse::error(404, QStringLiteral("cloud_library_unavailable"),
                                  QStringLiteral("This server has no cloud library.")));
        return;
    }
    if (head == QLatin1String("devices") && caller.authenticated() && rest.size() == 2
        && method == "DELETE") {
        const QString target = rest.at(1) == QLatin1String("self") ? caller.device->id : rest.at(1);
        if (target != caller.device->id && caller.scope() != Scope::Full) {
            reply(forbidden(QStringLiteral("Only a full device can remove another device.")));
            return;
        }
        if (!m_auth->revoke(target)) {
            reply(notFound());
            return;
        }
        m_tools->stopDevice(target);
        reply(HttpResponse::json(200, "{\"revoked\":true}"));
        return;
    }

    // Everything below is about one title the viewer must be allowed to see.
    if ((head == QLatin1String("stream") || head == QLatin1String("subtitles")
         || head == QLatin1String("story"))
        && rest.size() >= 2) {
        const LibraryTitle *title = m_library.title(rest.at(1));
        // A title the viewer may not see answers exactly like one that does
        // not exist, so a Kids device cannot even confirm it is there.
        if (title == nullptr || !MediaLibrary::visible(*title, *maturity)) {
            reply(notFound());
            return;
        }
        if (head == QLatin1String("story") && rest.size() == 2 && method == "GET") {
            reply(story(*title));
            return;
        }
        if (!title->available) {
            reply(unavailableSource());
            return;
        }
        if (head == QLatin1String("subtitles")) {
            if (rest.size() == 2 && method == "GET") {
                reply(subtitleList(*title));
                return;
            }
            if (rest.size() == 3 && method == "GET") {
                subtitleFile(request, exchange, *title, rest.at(2));
                return;
            }
        }
        if (head == QLatin1String("stream")) {
            if (rest.size() == 2 && (method == "GET" || method == "HEAD")) {
                reply(HttpResponse::fromFile(request, title->item.absolutePath,
                                         videoType(title->item.absolutePath), "private, no-transform"));
                return;
            }
            if (rest.size() == 3 && rest.at(2) == QLatin1String("info") && method == "GET") {
                m_tools->probe(title->item.absolutePath, [this, request, exchange](QJsonObject info) {
                    info.insert(QStringLiteral("hls"), m_tools->encoderAvailable());
                    info.insert(QStringLiteral("fmp4"), m_tools->encoderAvailable());
                    respond(request, exchange, ok(info));
                });
                return;
            }
            if (rest.size() == 3 && rest.at(2) == QLatin1String("fmp4") && method == "GET") {
                fmp4Stream(request, exchange, caller, *title);
                return;
            }
            if (rest.size() == 3 && rest.at(2) == QLatin1String("ticket") && method == "POST"
                && caller.authenticated()) {
                reply(ticket(caller, *title));
                return;
            }
            if (rest.size() >= 4 && rest.at(2) == QLatin1String("hls")) {
                if (rest.size() == 4 && rest.at(3) == QLatin1String("master.m3u8") && method == "GET") {
                    hlsMaster(request, exchange, caller, *title);
                    return;
                }
                if (rest.size() == 5 && method == "GET") {
                    reply(hlsFile(request, *title, rest.at(3), rest.at(4)));
                    return;
                }
                if (rest.size() == 4 && method == "DELETE") {
                    reply(m_tools->stopSession(title->id, rest.at(3))
                              ? HttpResponse::json(200, "{\"stopped\":true}")
                              : notFound());
                    return;
                }
            }
        }
    }
    reply(notFound());
}

std::optional<int> MediaServer::viewerMaturity(const HttpRequest &request, const Caller &caller,
                                               HttpResponse *error)
{
    int level = caller.scope() == Scope::Kids ? kKids : kAdult;
    QString profileId = QString::fromUtf8(request.header("x-marquee-profile"));
    if (profileId.isEmpty()) {
        profileId = request.query.queryItemValue(QStringLiteral("profile"));
    }
    if (profileId.isEmpty()) {
        return level;
    }
    const std::optional<Profile> profile = profileStore().profile(profileId);
    if (!profile) {
        *error = HttpResponse::error(404, QStringLiteral("profile_not_found"),
                                     QStringLiteral("No such profile."));
        return std::nullopt;
    }
    if (caller.scope() == Scope::Kids && profile->maturityLevel > kKids) {
        *error = forbidden(QStringLiteral("This device may only reach Kids profiles."));
        return std::nullopt;
    }
    return std::min(level, profile->maturityLevel);
}

HttpResponse MediaServer::capabilities(const Caller &caller) const
{
    const QString name = m_options.name.isEmpty() ? QHostInfo::localHostName() : m_options.name;
    QJsonObject object{
        {QStringLiteral("server"), QStringLiteral("marquee-server")},
        {QStringLiteral("kind"), QStringLiteral("marquee-server")},
        {QStringLiteral("name"), name},
        {QStringLiteral("api"), 1},
        {QStringLiteral("version"), QCoreApplication::applicationVersion()},
        {QStringLiteral("hls"), m_tools->encoderAvailable()},
        {QStringLiteral("fmp4"), m_tools->encoderAvailable()},
        {QStringLiteral("direct_play"), true},
        {QStringLiteral("subtitles"), QJsonArray{QStringLiteral("srt"), QStringLiteral("vtt")}},
        {QStringLiteral("story"), true},
        {QStringLiteral("watch_state"), true},
        {QStringLiteral("cloud_library"), false},
        {QStringLiteral("scope"), scopeName(caller.scope())},
        {QStringLiteral("library_ready"), m_library.hasProjection()},
    };
    if (caller.device) {
        object.insert(QStringLiteral("device_id"), caller.device->id);
        object.insert(QStringLiteral("device_name"), caller.device->name);
    }
    return ok(object);
}

HttpResponse MediaServer::pairStart(const HttpRequest &request, const Caller &caller)
{
    const QJsonObject body = QJsonDocument::fromJson(request.body).object();
    const std::optional<Scope> requested =
        scopeFromName(body.value(QLatin1String("scope")).toString());
    if (!requested) {
        return HttpResponse::error(400, QStringLiteral("bad_scope"), QStringLiteral("Scope is full or kids."));
    }
    // A Kids device can only bring in another Kids device.
    Scope scope = *requested;
    if (caller.device && caller.device->scope == Scope::Kids) {
        scope = Scope::Kids;
    }
    const QString deviceName = body.value(QLatin1String("device_name")).toString().trimmed().left(64);
    qint64 retryAfter = 0;
    const auto started = m_auth->startPairing(deviceName, scope, request.peer,
                                              QDateTime::currentDateTimeUtc(), &retryAfter);
    if (!started) {
        HttpResponse limited = HttpResponse::error(429, QStringLiteral("rate_limited"),
                                                   QStringLiteral("Too many pairing attempts."));
        limited.setHeader("Retry-After", QByteArray::number(retryAfter));
        return limited;
    }
    QJsonObject object{{QStringLiteral("pairing_id"), started->pairingId},
                       {QStringLiteral("expires_in"), started->expiresInSeconds},
                       {QStringLiteral("code_length"), 6},
                       {QStringLiteral("scope"), scopeName(started->scope)}};
    if (caller.device) {
        // A paired device shows the code to the person holding the new one.
        object.insert(QStringLiteral("code"), started->code);
        object.insert(QStringLiteral("approval"), QStringLiteral("paired-device"));
    } else {
        object.insert(QStringLiteral("approval"), QStringLiteral("server-console"));
        emit pairingCodeIssued(started->code, deviceName, scopeName(started->scope));
    }
    return ok(object);
}

HttpResponse MediaServer::pairClaim(const HttpRequest &request)
{
    const QJsonObject body = QJsonDocument::fromJson(request.body).object();
    const auto result = m_auth->claim(body.value(QLatin1String("code")).toString().trimmed(),
                                      body.value(QLatin1String("pairing_id")).toString(),
                                      body.value(QLatin1String("device_name")).toString(),
                                      request.peer, QDateTime::currentDateTimeUtc());
    switch (result.status) {
    case DeviceAuth::ClaimStatus::Paired:
        qCInfo(logServer) << "paired device" << result.device.id << scopeName(result.device.scope);
        return ok({{QStringLiteral("token"), result.token},
                   {QStringLiteral("token_type"), QStringLiteral("Bearer")},
                   {QStringLiteral("scope"), scopeName(result.device.scope)},
                   {QStringLiteral("device_id"), result.device.id},
                   {QStringLiteral("device_name"), result.device.name}});
    case DeviceAuth::ClaimStatus::WrongCode:
        return HttpResponse::error(401, QStringLiteral("wrong_code"), QStringLiteral("That code is not right."));
    case DeviceAuth::ClaimStatus::Expired:
        return HttpResponse::error(410, QStringLiteral("expired"), QStringLiteral("That pairing has expired."));
    case DeviceAuth::ClaimStatus::RateLimited: {
        HttpResponse limited = HttpResponse::error(429, QStringLiteral("rate_limited"),
                                                   QStringLiteral("Too many wrong codes. Wait and try again."));
        limited.setHeader("Retry-After", QByteArray::number(result.retryAfterSeconds));
        return limited;
    }
    case DeviceAuth::ClaimStatus::Malformed:
        break;
    }
    return HttpResponse::error(400, QStringLiteral("bad_code"), QStringLiteral("A code is six digits."));
}

HttpResponse MediaServer::catalog(const HttpRequest &request, int maturity) const
{
    if (!m_library.hasProjection()) {
        // Not an empty library: the first scan has not finished. A client
        // keeps what it has cached and asks again.
        HttpResponse loading = HttpResponse::error(503, QStringLiteral("library_loading"),
                                                   QStringLiteral("The library is still being read."));
        loading.setHeader("Retry-After", "2");
        return loading;
    }
    QJsonObject object = m_library.catalog(maturity, request.query.queryItemValue(QStringLiteral("cursor")));
    object.insert(QStringLiteral("maturity"), maturityName(maturity));
    object.insert(QStringLiteral("unavailable_sources"), static_cast<int>(m_unavailableRootIds.size()));
    return ok(object);
}

HttpResponse MediaServer::artwork(const HttpRequest &request, const QString &id, const QString &kind,
                                  int maturity) const
{
    QString path;
    bool available = true;
    if (const LibraryTitle *title = m_library.title(id)) {
        if (!MediaLibrary::visible(*title, maturity)) {
            return notFound();
        }
        available = title->available;
        const MediaItem &item = title->item;
        if (kind == QLatin1String("poster")) {
            path = item.displayPosterPath();
        } else if (kind == QLatin1String("fanart")) {
            path = item.displayBackdropPath();
        } else if (kind == QLatin1String("thumb")) {
            path = !item.episodeStillAbsolutePath.isEmpty() ? item.episodeStillAbsolutePath
                : !item.tmdbEpisodeStillAbsolutePath.isEmpty() ? item.tmdbEpisodeStillAbsolutePath
                : item.isMovie() ? item.displayPosterPath()
                                 : QString();
        }
    } else if (const LibraryShow *show = m_library.show(id)) {
        if (!m_library.showVisible(*show, maturity)) {
            return notFound();
        }
        available = false;
        for (const QString &episodeId : show->episodeIds) {
            const LibraryTitle *episode = m_library.title(episodeId);
            if (episode == nullptr || !episode->available) {
                continue;
            }
            const MediaItem &item = episode->item;
            const QString candidate = kind == QLatin1String("poster") ? item.gridShowPosterPath()
                : kind == QLatin1String("fanart")
                    ? (item.showBackdropAbsolutePath.isEmpty() ? item.tmdbBackdropAbsolutePath
                                                               : item.showBackdropAbsolutePath)
                    : QString();
            if (!candidate.isEmpty()) {
                path = candidate;
                available = true;
                break;
            }
        }
        if (path.isEmpty()) {
            return notFound();
        }
    } else {
        return notFound();
    }
    if (path.isEmpty()) {
        return notFound();
    }
    // Cached TMDB art lives in the app's cache, but sidecars live on the
    // library drive, which must not be touched while it is gone.
    if (!available && !path.startsWith(AppPaths::cacheDirectory())) {
        return unavailableSource();
    }
    return HttpResponse::fromFile(request, path, imageType(path), "private, max-age=86400");
}

HttpResponse MediaServer::subtitleList(const LibraryTitle &title) const
{
    QJsonArray list;
    const QList<SidecarSubtitle> found = SubtitleDiscovery::discover(title.item.absolutePath);
    for (qsizetype index = 0; index < found.size(); ++index) {
        const SidecarSubtitle &subtitle = found.at(index);
        const QString format = QFileInfo(subtitle.path).suffix().toLower();
        const QString language = languageName(subtitle.language);
        list.append(QJsonObject{
            {QStringLiteral("index"), static_cast<int>(index)},
            {QStringLiteral("language"), subtitle.language},
            {QStringLiteral("label"), language.isEmpty() ? QStringLiteral("Subtitles %1").arg(index + 1)
                                                         : language},
            {QStringLiteral("format"), format},
            {QStringLiteral("vtt"), QStringLiteral("%1.vtt").arg(index)},
        });
    }
    return ok({{QStringLiteral("id"), title.id}, {QStringLiteral("subtitles"), list}});
}

void MediaServer::subtitleFile(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                               const LibraryTitle &title, const QString &file)
{
    const auto reply = [&](HttpResponse response) { respond(request, exchange, std::move(response)); };
    const qsizetype dot = file.indexOf(QLatin1Char('.'));
    bool numeric = false;
    const int index = file.left(dot).toInt(&numeric);
    const QString wanted = dot > 0 ? file.mid(dot + 1) : QString();
    const QList<SidecarSubtitle> found = SubtitleDiscovery::discover(title.item.absolutePath);
    if (!numeric || index < 0 || index >= found.size()
        || (wanted != QLatin1String("vtt") && wanted != QLatin1String("srt"))) {
        reply(notFound());
        return;
    }
    const QString path = found.at(index).path;
    const QString format = QFileInfo(path).suffix().toLower();
    if (wanted == QLatin1String("srt")) {
        if (format != QLatin1String("srt")) {
            reply(notFound());
            return;
        }
        reply(HttpResponse::fromFile(request, path, "application/x-subrip; charset=utf-8", "private, max-age=3600"));
        return;
    }
    if (format == QLatin1String("srt") || format == QLatin1String("vtt")) {
        QFile source(path);
        if (!source.open(QIODevice::ReadOnly) || source.size() > 10 * 1024 * 1024) {
            reply(notFound());
            return;
        }
        reply(HttpResponse::bytes(200, srtToWebVtt(source.readAll()), "text/vtt; charset=utf-8"));
        return;
    }
    // ASS and SSA: ffmpeg writes the cues as WebVTT, styling dropped.
    const QString ffmpeg = findProgram(m_options.ffmpeg, QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        reply(HttpResponse::error(415, QStringLiteral("unsupported_subtitle"),
                                  QStringLiteral("This subtitle format needs ffmpeg on the server.")));
        return;
    }
    auto *process = new QProcess(this);
    process->setStandardInputFile(QProcess::nullDevice());
    connect(process, &QProcess::finished, this, [this, process, request, exchange](int exitCode) {
        const QByteArray output = process->readAllStandardOutput();
        process->deleteLater();
        respond(request, exchange,
                exitCode == 0 ? HttpResponse::bytes(200, output, "text/vtt; charset=utf-8")
                              : HttpResponse::error(500, QStringLiteral("subtitle_failed"),
                                                    QStringLiteral("The subtitles could not be converted.")));
    });
    QTimer::singleShot(20'000, process, [process] { process->kill(); });
    process->start(ffmpeg, {QStringLiteral("-nostdin"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                            QStringLiteral("-i"), QStringLiteral("file:") + path, QStringLiteral("-f"),
                            QStringLiteral("webvtt"), QStringLiteral("pipe:1")});
}

HttpResponse MediaServer::story(const LibraryTitle &title) const
{
    if (!title.story || m_storyMap.isEmpty()) {
        return notFound();
    }
    QJsonObject map = QJsonDocument::fromJson(m_storyMap).object();
    map.insert(QStringLiteral("title_id"), title.id);
    HttpResponse response = ok(map);
    response.setHeader("Cache-Control", "private, max-age=86400");
    return response;
}

HttpResponse MediaServer::ticket(const Caller &caller, const LibraryTitle &title) const
{
    const QString value = m_auth->issueTicket(*caller.device, title.id, QDateTime::currentDateTimeUtc());
    const QString query = QStringLiteral("?ticket=") + value;
    return ok({{QStringLiteral("ticket"), value},
               {QStringLiteral("expires_in"), DeviceAuth::ticketLifetimeSeconds()},
               {QStringLiteral("stream_url"), QStringLiteral("/api/v1/stream/%1").arg(title.id) + query},
               {QStringLiteral("hls_url"),
                QStringLiteral("/api/v1/stream/%1/hls/master.m3u8").arg(title.id) + query}});
}

void MediaServer::fmp4Stream(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                             const Caller &caller, const LibraryTitle &title)
{
    if (!m_tools->encoderAvailable()) {
        respond(request, exchange,
                HttpResponse::error(501, QStringLiteral("stream_unavailable"),
                                    QStringLiteral("This server has no ffmpeg, so it plays files as they are.")));
        return;
    }
    const QString deviceId = caller.device ? caller.device->id : caller.ticket->deviceId;
    const int audio = std::max(0, request.query.queryItemValue(QStringLiteral("audio")).toInt());
    const double start = std::max(0.0, request.query.queryItemValue(QStringLiteral("start")).toDouble());
    const QString titleId = title.id;
    const QString path = title.item.absolutePath;
    m_tools->probe(path, [this, request, exchange, deviceId, audio, start, titleId, path](const QJsonObject &info) {
        if (!exchange->isOpen()) {
            return;
        }
        HttpResponse response;
        response.setHeader("Content-Type", "video/mp4");
        response.setHeader("Cache-Control", "no-store");
        response.stream = m_tools->startStream(encodeRequest(info, titleId, deviceId, path, audio, start));
        respond(request, exchange, std::move(response));
    });
}

void MediaServer::hlsMaster(const HttpRequest &request, const std::shared_ptr<HttpExchange> &exchange,
                            const Caller &caller, const LibraryTitle &title)
{
    if (!m_tools->encoderAvailable()) {
        respond(request, exchange,
                HttpResponse::error(501, QStringLiteral("hls_unavailable"),
                                    QStringLiteral("This server has no ffmpeg, so it plays files as they are.")));
        return;
    }
    // The playlists a native player fetches next carry a ticket, because it
    // will not repeat the header this request came with.
    QString ticket = request.query.queryItemValue(QStringLiteral("ticket"));
    if (caller.device) {
        ticket = m_auth->issueTicket(*caller.device, title.id, QDateTime::currentDateTimeUtc());
    }
    const QString deviceId = caller.device ? caller.device->id : caller.ticket->deviceId;
    const int audio = std::max(0, request.query.queryItemValue(QStringLiteral("audio")).toInt());
    const double start = std::max(0.0, request.query.queryItemValue(QStringLiteral("start")).toDouble());
    const QString titleId = title.id;
    const QString path = title.item.absolutePath;
    m_tools->probe(path, [this, request, exchange, ticket, deviceId, audio, start, titleId, path](
                             const QJsonObject &info) {
        if (!exchange->isOpen()) {
            return;
        }
        const QString session = m_tools->startHls(encodeRequest(info, titleId, deviceId, path, audio, start));
        exchange->onClosed([this, titleId, session] {
            // The player hung up before the stream was ready: nobody will
            // ask for its segments.
            if (m_tools->sessionCount() > 0) {
                m_tools->stopSession(titleId, session);
            }
        });
        m_tools->whenReady(session, [this, request, exchange, ticket, session](bool ready) {
            exchange->onClosed({});
            if (!ready) {
                respond(request, exchange,
                        HttpResponse::error(500, QStringLiteral("hls_failed"),
                                            QStringLiteral("The stream could not be prepared.")));
                return;
            }
            const QByteArray master = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-STREAM-INF:BANDWIDTH=6000000\n"
                + session.toLatin1() + "/index.m3u8?ticket=" + ticket.toLatin1() + "\n";
            HttpResponse response = HttpResponse::bytes(200, master, "application/vnd.apple.mpegurl");
            response.setHeader("Cache-Control", "no-store");
            response.setHeader("X-Marquee-Hls-Session", session.toLatin1());
            respond(request, exchange, response);
        });
    });
}

HttpResponse MediaServer::hlsFile(const HttpRequest &request, const LibraryTitle &title,
                                  const QString &session, const QString &file) const
{
    const QString path = m_tools->sessionFile(title.id, session, file);
    if (path.isEmpty()) {
        return notFound();
    }
    if (file == QLatin1String("index.m3u8")) {
        QFile playlist(path);
        if (!playlist.open(QIODevice::ReadOnly)) {
            return notFound();
        }
        const QByteArray ticket = request.query.queryItemValue(QStringLiteral("ticket")).toLatin1();
        QByteArray rewritten;
        for (const QByteArray &line : playlist.readAll().split('\n')) {
            if (!line.isEmpty() && !line.startsWith('#') && !ticket.isEmpty()) {
                rewritten += line + "?ticket=" + ticket + '\n';
            } else if (!line.isEmpty()) {
                rewritten += line + '\n';
            }
            // A growing playlist is played from its start, not from its
            // newest segment as a live one would be.
            if (line.startsWith("#EXTM3U")) {
                rewritten += "#EXT-X-START:TIME-OFFSET=0\n";
            }
        }
        HttpResponse response = HttpResponse::bytes(200, rewritten, "application/vnd.apple.mpegurl");
        response.setHeader("Cache-Control", "no-store");
        return response;
    }
    return HttpResponse::fromFile(request, path, "video/mp2t", "private, max-age=3600");
}

HttpResponse MediaServer::profiles(const Caller &caller)
{
    QJsonArray list;
    for (const Profile &profile : profileStore().profiles()) {
        if (caller.scope() == Scope::Kids && profile.maturityLevel > kKids) {
            continue;
        }
        list.append(QJsonObject{{QStringLiteral("id"), profile.id},
                                {QStringLiteral("name"), profile.name},
                                {QStringLiteral("avatar_icon"), profile.avatarIcon},
                                {QStringLiteral("avatar_color"), profile.avatarColor},
                                {QStringLiteral("maturity"), maturityName(profile.maturityLevel)},
                                {QStringLiteral("maturity_level"), profile.maturityLevel},
                                {QStringLiteral("kids"), profile.maturityLevel == kKids}});
    }
    return ok({{QStringLiteral("profiles"), list}});
}

HttpResponse MediaServer::watchState(const HttpRequest &request, const QString &profileId, int maturity)
{
    const QDateTime since = parseTime(request.query.queryItemValue(QStringLiteral("since")));
    QJsonArray entries;
    for (const CatalogStore::WatchProgressRow &row : catalogStore().watchProgress(profileId)) {
        const LibraryTitle *title = m_library.title(m_library.titleIdForMedia(row.mediaId));
        if (title == nullptr || !MediaLibrary::visible(*title, maturity)) {
            continue;
        }
        if (since.isValid() && row.updatedAt <= since) {
            continue;
        }
        entries.append(QJsonObject{{QStringLiteral("id"), title->id},
                                   {QStringLiteral("position_ms"), row.positionMs},
                                   {QStringLiteral("duration_ms"), row.durationMs},
                                   {QStringLiteral("watched"), row.completed},
                                   {QStringLiteral("updated_at"), row.updatedAt.toString(Qt::ISODateWithMs)}});
    }
    return ok({{QStringLiteral("profile_id"), profileId},
               {QStringLiteral("server_time"),
                QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
               {QStringLiteral("entries"), entries}});
}

HttpResponse MediaServer::mergeWatchState(const HttpRequest &request, const QString &profileId,
                                          int maturity)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(request.body, &parseError);
    const QJsonArray entries = document.object().value(QLatin1String("entries")).toArray();
    if (!document.isObject() || entries.size() > kMaxWatchEntries) {
        return HttpResponse::error(400, QStringLiteral("bad_request"),
                                   QStringLiteral("Send {\"entries\": [...]} with at most 1000 entries."));
    }
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QJsonArray applied;
    QJsonArray ignored;
    QSet<QString> touched;
    CatalogStore &store = catalogStore();
    for (const QJsonValue &value : entries) {
        const QJsonObject entry = value.toObject();
        const QString id = entry.value(QLatin1String("id")).toString();
        const LibraryTitle *title = m_library.title(id);
        const auto ignore = [&](const QString &reason) {
            ignored.append(QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("reason"), reason}});
        };
        if (title == nullptr || !MediaLibrary::visible(*title, maturity)) {
            ignore(QStringLiteral("unknown_title"));
            continue;
        }
        qint64 position = std::max<qint64>(0, entry.value(QLatin1String("position_ms")).toInteger());
        const qint64 duration = std::max<qint64>(0, entry.value(QLatin1String("duration_ms")).toInteger());
        // The rules the desktop player records by: watched at 90 % or inside
        // the last five minutes, a resume point only past two minutes of a
        // title at least five minutes long, a watched title resumes at zero.
        const bool watched = entry.value(QLatin1String("watched")).toBool()
            || PlayerController::watchedToTheEnd(position, duration);
        if (watched) {
            position = 0;
        } else if (position > 0 && !PlayerController::isResumePoint(position, duration)) {
            ignore(QStringLiteral("not_a_resume_point"));
            continue;
        }
        QDateTime updatedAt = parseTime(entry.value(QLatin1String("updated_at")).toString());
        // A clock running ahead would otherwise win every later merge.
        if (!updatedAt.isValid() || updatedAt > now) {
            updatedAt = now;
        }
        const bool written = store.mergeWatchProgress(
            profileId, CatalogStore::WatchProgressRow{.mediaId = title->item.id,
                                                      .positionMs = position,
                                                      .durationMs = duration,
                                                      .completed = watched,
                                                      .updatedAt = updatedAt});
        touched.insert(title->item.id);
        if (written) {
            applied.append(id);
        } else {
            ignore(QStringLiteral("stale"));
        }
    }
    QJsonArray current;
    for (const CatalogStore::WatchProgressRow &row : store.watchProgress(profileId)) {
        if (!touched.contains(row.mediaId)) {
            continue;
        }
        current.append(QJsonObject{{QStringLiteral("id"), m_library.titleIdForMedia(row.mediaId)},
                                   {QStringLiteral("position_ms"), row.positionMs},
                                   {QStringLiteral("duration_ms"), row.durationMs},
                                   {QStringLiteral("watched"), row.completed},
                                   {QStringLiteral("updated_at"), row.updatedAt.toString(Qt::ISODateWithMs)}});
    }
    return ok({{QStringLiteral("applied"), applied},
               {QStringLiteral("ignored"), ignored},
               {QStringLiteral("entries"), current}});
}

HttpResponse MediaServer::staticFile(const HttpRequest &request) const
{
    QString path = QDir::cleanPath(request.path);
    if (path == QLatin1String("/") || path.isEmpty()) {
        path = QStringLiteral("/index.html");
    }
    // cleanPath folds "/a/../b" but keeps a leading "..": anything that would
    // climb out of the web root, or names a hidden file, is not served.
    if (!path.startsWith(QLatin1Char('/')) || path.contains(QLatin1String("..")) || path.contains(QLatin1String("/."))
        || path.contains(QLatin1Char('\\'))) {
        return notFound();
    }
    static const QHash<QString, QByteArray> types{
        {QStringLiteral("html"), "text/html; charset=utf-8"},
        {QStringLiteral("js"), "text/javascript; charset=utf-8"},
        {QStringLiteral("mjs"), "text/javascript; charset=utf-8"},
        {QStringLiteral("css"), "text/css; charset=utf-8"},
        {QStringLiteral("json"), "application/json"},
        {QStringLiteral("webmanifest"), "application/manifest+json"},
        {QStringLiteral("png"), "image/png"},
        {QStringLiteral("svg"), "image/svg+xml"},
        {QStringLiteral("ico"), "image/x-icon"},
    };
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (!types.contains(suffix)) {
        return notFound();
    }
    const QString root = m_options.webRoot.isEmpty() ? QStringLiteral(":/web") : m_options.webRoot;
    const QString file = root + path;
    if (!QFileInfo(file).isFile()) {
        return notFound();
    }
    // Revalidated every time; the service worker keeps the offline copy.
    HttpResponse response = HttpResponse::fromFile(request, file, types.value(suffix), "no-cache");
    if (suffix == QLatin1String("html")) {
        response.setHeader(
            "Content-Security-Policy",
            "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' blob: data:; "
            "media-src 'self' blob: http: https:; connect-src 'self' http: https:; worker-src 'self'; "
            "manifest-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'; "
            "frame-ancestors 'none'");
        response.setHeader("X-Frame-Options", "DENY");
    }
    if (path == QLatin1String("/sw.js")) {
        response.setHeader("Service-Worker-Allowed", "/");
    }
    return response;
}

} // namespace server
