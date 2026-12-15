#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QString>
#include <QVector>

#include <memory>
#include <optional>

class QLockFile;

namespace server
{

/// What a paired device may reach. A Kids device sees only what a Kids
/// profile may see, on every route, and can never reach cloud acquisition.
enum class Scope
{
    Full,
    Kids
};

[[nodiscard]] QString scopeName(Scope scope);
[[nodiscard]] std::optional<Scope> scopeFromName(const QString &name);

struct Device
{
    QString id;
    QString name;
    Scope scope{Scope::Full};
    /// SHA-256 of the bearer token; the token itself is never stored.
    QByteArray tokenHash;
    QDateTime createdAt;
};

/// Paired devices, the 6-digit pairing codes that admit new ones, and the
/// signed stream tickets a native player uses where it cannot send a header.
///
/// Tokens are 256-bit random values handed out once; only their SHA-256 is
/// kept (`devices.json`, mode 0600). A presented token is hashed and compared
/// in constant time against every stored hash, so neither a near miss nor the
/// device it nearly matched shows in the timing. Pairing codes live five
/// minutes, a pairing dies after five wrong codes, a peer is refused after
/// five wrong codes in ten minutes, and the whole server after thirty, so the
/// million codes cannot be walked.
///
/// `devices.json` is the record, shared with `marquee-server --revoke` run
/// beside a live server: it is read again whenever it changes on disk, and
/// every change is a read, modify and write under a lock file, so a device
/// unpaired from the command line loses access at once and stays unpaired.
class DeviceAuth final
{
public:
    /// `directory` holds `devices.json` and the ticket key.
    explicit DeviceAuth(QString directory);

    [[nodiscard]] std::optional<Device> authenticate(const QByteArray &authorizationHeader) const;
    [[nodiscard]] std::optional<Device> device(const QString &deviceId) const;
    [[nodiscard]] QVector<Device> devices() const;
    bool revoke(const QString &deviceId);

    struct PairingStarted
    {
        QString pairingId;
        QString code;
        Scope scope{Scope::Full};
        qint64 expiresInSeconds{0};
    };
    /// Opens a pairing for `deviceName`. Null when `peer` or the server has
    /// opened too many lately; `retryAfterSeconds` then says how long to wait.
    std::optional<PairingStarted> startPairing(const QString &deviceName, Scope scope,
                                               const QHostAddress &peer, const QDateTime &now,
                                               qint64 *retryAfterSeconds);

    enum class ClaimStatus
    {
        Paired,
        WrongCode,
        Expired,
        RateLimited,
        Malformed
    };
    struct ClaimResult
    {
        ClaimStatus status{ClaimStatus::Malformed};
        QString token;
        Device device;
        qint64 retryAfterSeconds{0};
    };
    /// Exchanges a code for a device token. `pairingId` narrows the code to
    /// one pairing; without it the code is matched against every open one.
    ClaimResult claim(const QString &code, const QString &pairingId, const QString &deviceName,
                      const QHostAddress &peer, const QDateTime &now);

    struct Ticket
    {
        QString titleId;
        QString deviceId;
        Scope scope{Scope::Full};
    };
    /// A signed, expiring grant to stream `titleId` (and its subtitles and
    /// HLS segments), for a player that cannot send `Authorization`.
    [[nodiscard]] QString issueTicket(const Device &device, const QString &titleId,
                                      const QDateTime &now) const;
    /// The grant, when the signature holds, it has not expired and its
    /// device is still paired.
    [[nodiscard]] std::optional<Ticket> verifyTicket(const QString &ticket,
                                                     const QDateTime &now) const;

    [[nodiscard]] static qint64 ticketLifetimeSeconds();
    [[nodiscard]] QString storageError() const { return m_storageError; }

private:
    struct Pending
    {
        QString id;
        QString code;
        QString deviceName;
        Scope scope{Scope::Full};
        QDateTime expiresAt;
        int failures{0};
    };
    struct Window
    {
        QDateTime start;
        int count{0};
    };

    struct FileStamp
    {
        bool exists{false};
        qint64 modifiedMs{0};
        qint64 size{0};
        bool operator==(const FileStamp &) const = default;
    };

    void load();
    void readDevices() const;
    void refresh() const;
    void save();
    [[nodiscard]] std::unique_ptr<QLockFile> lockForChange();
    [[nodiscard]] QString devicesPath() const;
    [[nodiscard]] FileStamp stamp() const;
    void prune(const QDateTime &now);
    static bool bump(Window &window, const QDateTime &now, qint64 windowSeconds, int limit,
                     qint64 *retryAfter);
    [[nodiscard]] QByteArray sign(const QByteArray &payload) const;

    QString m_directory;
    // The last read of devices.json, refreshed by the const lookups.
    mutable QVector<Device> m_devices;
    mutable FileStamp m_stamp;
    QByteArray m_ticketKey;
    QHash<QString, Pending> m_pending;
    QHash<QString, Window> m_startsByPeer;
    QHash<QString, Window> m_failuresByPeer;
    Window m_failuresAll;
    mutable QString m_storageError;
};

} // namespace server
