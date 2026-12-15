#include "server/DeviceAuth.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QSaveFile>

#include "server/HttpServer.hpp"
#include "server/ServerLog.hpp"

namespace server
{
namespace
{
constexpr qint64 kCodeLifetimeSeconds = 5 * 60;
constexpr int kFailuresPerPairing = 5;
constexpr qint64 kFailureWindowSeconds = 10 * 60;
constexpr int kFailuresPerPeer = 5;
constexpr int kFailuresAllPeers = 30;
constexpr qint64 kStartWindowSeconds = 10 * 60;
constexpr int kStartsPerPeer = 10;
constexpr int kMaxPending = 20;
// Long enough for the longest film in one sitting, short enough that a
// ticket copied out of a playlist is soon worthless.
constexpr qint64 kTicketLifetimeSeconds = 6 * 60 * 60;

[[nodiscard]] QByteArray randomBytes(int count)
{
    QByteArray bytes(count, Qt::Uninitialized);
    QRandomGenerator *generator = QRandomGenerator::system();
    for (int index = 0; index < count; ++index) {
        bytes[index] = static_cast<char>(generator->bounded(256));
    }
    return bytes;
}

[[nodiscard]] QString randomId(int bytes)
{
    return QString::fromLatin1(randomBytes(bytes).toHex());
}

[[nodiscard]] QByteArray base64Url(const QByteArray &bytes)
{
    return bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

[[nodiscard]] QByteArray hashToken(const QByteArray &token)
{
    return QCryptographicHash::hash(token, QCryptographicHash::Sha256);
}

[[nodiscard]] QString peerKey(const QHostAddress &peer)
{
    // An IPv4 client on a dual-stack socket arrives as ::ffff:a.b.c.d; both
    // spellings are one peer.
    bool ok = false;
    const quint32 v4 = peer.toIPv4Address(&ok);
    return ok ? QHostAddress(v4).toString() : peer.toString();
}
} // namespace

QString scopeName(Scope scope)
{
    return scope == Scope::Kids ? QStringLiteral("kids") : QStringLiteral("full");
}

std::optional<Scope> scopeFromName(const QString &name)
{
    if (name.isEmpty() || name == QLatin1String("full")) {
        return Scope::Full;
    }
    if (name == QLatin1String("kids")) {
        return Scope::Kids;
    }
    return std::nullopt;
}

DeviceAuth::DeviceAuth(QString directory)
    : m_directory(std::move(directory))
{
    load();
}

QString DeviceAuth::devicesPath() const
{
    return QDir(m_directory).filePath(QStringLiteral("devices.json"));
}

DeviceAuth::FileStamp DeviceAuth::stamp() const
{
    const QFileInfo info(devicesPath());
    if (!info.exists()) {
        return {};
    }
    return {true, info.lastModified().toMSecsSinceEpoch(), info.size()};
}

void DeviceAuth::refresh() const
{
    // devices.json is the record. Another process (`marquee-server
    // --revoke`) may have changed it since it was read; a stat per request
    // notices.
    if (stamp() != m_stamp) {
        readDevices();
    }
}

qint64 DeviceAuth::ticketLifetimeSeconds()
{
    return kTicketLifetimeSeconds;
}

void DeviceAuth::load()
{
    QDir().mkpath(m_directory);
    QFile keyFile(QDir(m_directory).filePath(QStringLiteral("ticket.key")));
    if (keyFile.open(QIODevice::ReadOnly)) {
        m_ticketKey = QByteArray::fromHex(keyFile.readAll().trimmed());
    }
    if (m_ticketKey.size() < 32) {
        m_ticketKey = randomBytes(32);
        QSaveFile out(keyFile.fileName());
        if (out.open(QIODevice::WriteOnly)) {
            out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            out.write(m_ticketKey.toHex());
            if (!out.commit()) {
                m_storageError = out.errorString();
            }
        }
    }

    readDevices();
}

void DeviceAuth::readDevices() const
{
    m_devices.clear();
    m_stamp = stamp();
    QFile file(devicesPath());
    if (!file.exists()) {
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        m_storageError = file.errorString();
        return;
    }
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!document.isObject()) {
        // A damaged file pairs nothing; it is left in place for the owner
        // rather than overwritten, until the next pairing saves over it.
        m_storageError = parseError.errorString();
        qCWarning(logServer) << "server: devices.json is unreadable:" << m_storageError;
        return;
    }
    for (const QJsonValue &value : document.object().value(QLatin1String("devices")).toArray()) {
        const QJsonObject object = value.toObject();
        Device device;
        device.id = object.value(QLatin1String("id")).toString();
        device.name = object.value(QLatin1String("name")).toString();
        device.scope = scopeFromName(object.value(QLatin1String("scope")).toString())
                           .value_or(Scope::Kids);
        device.tokenHash = QByteArray::fromHex(
            object.value(QLatin1String("token_sha256")).toString().toLatin1());
        device.createdAt = QDateTime::fromString(object.value(QLatin1String("created_at")).toString(),
                                                 Qt::ISODateWithMs);
        if (!device.id.isEmpty() && device.tokenHash.size() == 32) {
            m_devices.push_back(device);
        }
    }
}

void DeviceAuth::save()
{
    QJsonArray devices;
    for (const Device &device : std::as_const(m_devices)) {
        devices.append(QJsonObject{
            {QStringLiteral("id"), device.id},
            {QStringLiteral("name"), device.name},
            {QStringLiteral("scope"), scopeName(device.scope)},
            {QStringLiteral("token_sha256"), QString::fromLatin1(device.tokenHash.toHex())},
            {QStringLiteral("created_at"), device.createdAt.toUTC().toString(Qt::ISODateWithMs)}});
    }
    QSaveFile out(devicesPath());
    if (!out.open(QIODevice::WriteOnly)) {
        m_storageError = out.errorString();
        return;
    }
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    out.write(QJsonDocument(QJsonObject{{QStringLiteral("devices"), devices}}).toJson());
    if (!out.commit()) {
        m_storageError = out.errorString();
        qCWarning(logServer) << "server: devices.json not saved:" << m_storageError;
        return;
    }
    m_storageError.clear();
    m_stamp = stamp();
}

std::unique_ptr<QLockFile> DeviceAuth::lockForChange()
{
    // Pairing here and unpairing from the command line read, change and
    // write the same file; the lock keeps one from writing over the other.
    auto lock = std::make_unique<QLockFile>(devicesPath() + QStringLiteral(".lock"));
    lock->setStaleLockTime(30'000);
    if (!lock->tryLock(5'000)) {
        qCWarning(logServer) << "server: devices.json is locked by another process; changing it anyway";
    }
    refresh();
    return lock;
}

std::optional<Device> DeviceAuth::authenticate(const QByteArray &authorizationHeader) const
{
    const QByteArray header = authorizationHeader.trimmed();
    if (!header.startsWith("Bearer ") || header.size() <= 7) {
        return std::nullopt;
    }
    const QByteArray presented = hashToken(header.mid(7).trimmed());
    refresh();
    std::optional<Device> found;
    // Every stored hash is compared, match or not.
    for (const Device &device : m_devices) {
        if (constantTimeEquals(presented, device.tokenHash) && !found) {
            found = device;
        }
    }
    return found;
}

std::optional<Device> DeviceAuth::device(const QString &deviceId) const
{
    refresh();
    for (const Device &device : m_devices) {
        if (device.id == deviceId) {
            return device;
        }
    }
    return std::nullopt;
}

QVector<Device> DeviceAuth::devices() const
{
    refresh();
    return m_devices;
}

bool DeviceAuth::revoke(const QString &deviceId)
{
    const auto lock = lockForChange();
    const auto removed = m_devices.removeIf([&](const Device &device) { return device.id == deviceId; });
    if (removed > 0) {
        save();
    }
    return removed > 0;
}

bool DeviceAuth::bump(Window &window, const QDateTime &now, qint64 windowSeconds, int limit,
                      qint64 *retryAfter)
{
    if (!window.start.isValid() || window.start.secsTo(now) >= windowSeconds) {
        window = {now, 0};
    }
    if (window.count >= limit) {
        if (retryAfter != nullptr) {
            *retryAfter = std::max<qint64>(1, windowSeconds - window.start.secsTo(now));
        }
        return false;
    }
    ++window.count;
    return true;
}

void DeviceAuth::prune(const QDateTime &now)
{
    m_pending.removeIf([&](const auto &entry) { return entry.value().expiresAt <= now; });
}

std::optional<DeviceAuth::PairingStarted> DeviceAuth::startPairing(const QString &deviceName,
                                                                  Scope scope,
                                                                  const QHostAddress &peer,
                                                                  const QDateTime &now,
                                                                  qint64 *retryAfterSeconds)
{
    prune(now);
    if (!bump(m_startsByPeer[peerKey(peer)], now, kStartWindowSeconds, kStartsPerPeer,
              retryAfterSeconds)) {
        return std::nullopt;
    }
    if (m_pending.size() >= kMaxPending) {
        if (retryAfterSeconds != nullptr) {
            *retryAfterSeconds = kCodeLifetimeSeconds;
        }
        return std::nullopt;
    }
    Pending pending;
    pending.id = randomId(16);
    pending.code = QStringLiteral("%1").arg(QRandomGenerator::system()->bounded(1'000'000), 6, 10,
                                            QLatin1Char('0'));
    pending.deviceName = deviceName.left(64);
    pending.scope = scope;
    pending.expiresAt = now.addSecs(kCodeLifetimeSeconds);
    m_pending.insert(pending.id, pending);
    return PairingStarted{pending.id, pending.code, scope, kCodeLifetimeSeconds};
}

DeviceAuth::ClaimResult DeviceAuth::claim(const QString &code, const QString &pairingId,
                                          const QString &deviceName, const QHostAddress &peer,
                                          const QDateTime &now)
{
    ClaimResult result;
    prune(now);
    const QString key = peerKey(peer);
    Window &peerFailures = m_failuresByPeer[key];
    // Refused before the code is even looked at, so a locked-out peer learns
    // nothing more.
    for (Window *window : {&peerFailures, &m_failuresAll}) {
        if (window->start.isValid() && window->start.secsTo(now) < kFailureWindowSeconds
            && window->count >= (window == &m_failuresAll ? kFailuresAllPeers : kFailuresPerPeer)) {
            result.status = ClaimStatus::RateLimited;
            result.retryAfterSeconds = kFailureWindowSeconds - window->start.secsTo(now);
            return result;
        }
    }
    bool digitsOnly = code.size() == 6;
    for (const QChar character : code) {
        digitsOnly = digitsOnly && character >= QLatin1Char('0') && character <= QLatin1Char('9');
    }
    if (!digitsOnly) {
        result.status = ClaimStatus::Malformed;
        return result;
    }

    QString matched;
    if (!pairingId.isEmpty() && !m_pending.contains(pairingId)) {
        // Unknown or expired pairing: counted like a wrong code so pairing ids
        // cannot be probed for free.
        bump(peerFailures, now, kFailureWindowSeconds, kFailuresPerPeer, nullptr);
        bump(m_failuresAll, now, kFailureWindowSeconds, kFailuresAllPeers, nullptr);
        result.status = ClaimStatus::Expired;
        return result;
    }
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it) {
        if (!pairingId.isEmpty() && it.key() != pairingId) {
            continue;
        }
        if (constantTimeEquals(code.toLatin1(), it.value().code.toLatin1()) && matched.isEmpty()) {
            matched = it.key();
        }
    }
    if (matched.isEmpty()) {
        bump(peerFailures, now, kFailureWindowSeconds, kFailuresPerPeer, nullptr);
        bump(m_failuresAll, now, kFailureWindowSeconds, kFailuresAllPeers, nullptr);
        if (!pairingId.isEmpty()) {
            Pending &pending = m_pending[pairingId];
            if (++pending.failures >= kFailuresPerPairing) {
                m_pending.remove(pairingId);
            }
        }
        result.status = ClaimStatus::WrongCode;
        return result;
    }

    const Pending pending = m_pending.take(matched);
    const QByteArray token = "mq_" + base64Url(randomBytes(32));
    Device device;
    device.id = randomId(8);
    device.name = (deviceName.isEmpty() ? pending.deviceName : deviceName.left(64)).trimmed();
    if (device.name.isEmpty()) {
        device.name = QStringLiteral("Device");
    }
    device.scope = pending.scope;
    device.tokenHash = hashToken(token);
    device.createdAt = now;
    const auto lock = lockForChange();
    m_devices.push_back(device);
    save();
    result.status = ClaimStatus::Paired;
    result.token = QString::fromLatin1(token);
    result.device = device;
    return result;
}

QByteArray DeviceAuth::sign(const QByteArray &payload) const
{
    return base64Url(QMessageAuthenticationCode::hash(payload, m_ticketKey, QCryptographicHash::Sha256));
}

QString DeviceAuth::issueTicket(const Device &device, const QString &titleId,
                                const QDateTime &now) const
{
    const QByteArray payload = base64Url(
        QStringLiteral("1|%1|%2|%3|%4")
            .arg(titleId, device.id, device.scope == Scope::Kids ? QStringLiteral("k") : QStringLiteral("f"))
            .arg(now.addSecs(kTicketLifetimeSeconds).toSecsSinceEpoch())
            .toUtf8());
    return QString::fromLatin1(payload + '.' + sign(payload));
}

std::optional<DeviceAuth::Ticket> DeviceAuth::verifyTicket(const QString &ticket,
                                                           const QDateTime &now) const
{
    const QByteArray raw = ticket.toLatin1();
    const qsizetype dot = raw.indexOf('.');
    if (dot <= 0) {
        return std::nullopt;
    }
    const QByteArray payload = raw.left(dot);
    if (!constantTimeEquals(sign(payload), raw.mid(dot + 1))) {
        return std::nullopt;
    }
    const QStringList fields = QString::fromUtf8(
        QByteArray::fromBase64(payload, QByteArray::Base64UrlEncoding)).split(QLatin1Char('|'));
    if (fields.size() != 5 || fields.at(0) != QLatin1String("1")) {
        return std::nullopt;
    }
    if (fields.at(4).toLongLong() <= now.toSecsSinceEpoch()) {
        return std::nullopt;
    }
    // A revoked device's tickets die with it.
    const std::optional<Device> owner = device(fields.at(2));
    if (!owner) {
        return std::nullopt;
    }
    Ticket grant;
    grant.titleId = fields.at(1);
    grant.deviceId = owner->id;
    // The narrower of the ticket's scope and the device's current one.
    grant.scope = fields.at(3) == QLatin1String("k") || owner->scope == Scope::Kids ? Scope::Kids
                                                                                     : Scope::Full;
    return grant;
}

} // namespace server
