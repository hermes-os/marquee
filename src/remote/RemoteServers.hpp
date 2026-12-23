#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QNetworkAccessManager>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

#include <memory>

#include "remote/RemoteSync.hpp"
#include "remote/ServerStore.hpp"

/// The media servers on the Settings screen: add one by address, pair it
/// with a 6-digit code or a token, test it, switch it on or off, remove it.
/// Lives on the GUI thread; every request it makes is asynchronous with a
/// short timeout, so an address that never answers changes a status line
/// and nothing else. The catalog side of a server (its titles, artwork and
/// watch state) is `RemoteSync`'s, on the catalog worker's thread; this
/// model hears how each sync ended through `applySyncResult`.
class RemoteServers final : public QAbstractListModel
{
    Q_OBJECT

    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    /// What the last action on the screen came to, for a person.
    Q_PROPERTY(QString message READ message NOTIFY messageChanged)
    /// A request started from the screen is in flight.
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    /// The enabled servers the last sync could not reach, by name, but for
    /// one that needs pairing (`pairingNeeded`) whatever answers. Their
    /// titles stay in the library with the progress made on them.
    Q_PROPERTY(QStringList unreachableNames READ unreachableNames NOTIFY statusChanged)
    /// Some server is paired and, as far as this session has heard, still
    /// accepts this device, switched on or not: a clear of watch history
    /// reaches it, at once or when it answers again.
    Q_PROPERTY(bool anyPaired READ anyPaired NOTIFY pairingChanged)

public:
    enum Role {
        ServerIdRole = Qt::UserRole + 1,
        NameRole,
        AddressRole,
        EnabledRole,
        PairedRole,
        /// `checking`, `online`, `unreachable`, `unpaired`, `disabled`,
        /// `error`.
        StatusRole,
        StatusTextRole,
        KindRole,
        CloudLibraryRole,
    };
    Q_ENUM(Role)

    struct State
    {
        QString status{QStringLiteral("checking")};
        QString statusText{};
        QString kind{};
        bool cloudLibrary{false};
        bool restricted{false};
        QDateTime syncedAt{};
        // The server answered this device's token with 401. Kept apart from
        // `status`, which switching off or a check that gets no answer
        // replaces; a new token or an answer that accepts it clears it.
        bool refused{false};
    };

    explicit RemoteServers(ServerStore *store, QObject *parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] QVariant data(const QModelIndex &index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

    [[nodiscard]] QString message() const { return m_message; }
    [[nodiscard]] bool busy() const { return m_busy > 0; }
    [[nodiscard]] QStringList unreachableNames() const;
    [[nodiscard]] bool anyPaired() const;
    /// What `serverId` needs before its titles play, for a person: it has
    /// no token, or refused this device's. Empty when neither holds. Asked
    /// before its status, which a check that gets no answer replaces.
    [[nodiscard]] QString pairingNeeded(const QString &serverId) const;
    /// The token of every paired server by id, switched on or not: the
    /// servers a clear of watch history reaches.
    [[nodiscard]] QHash<QString, QByteArray> tokens() const;

    /// Adds the server at `address` (`media.example.com:8420`,
    /// `https://media.example.com`) under `name`, checks that it answers, and
    /// returns its id. Empty, with `message` saying why, for an address that
    /// is not one or is already added.
    Q_INVOKABLE QString addServer(const QString &address, const QString &name = QString());
    /// Asks the server to show a pairing code on its own console (Marquee's
    /// server does; Tape Machine's console makes codes itself).
    Q_INVOKABLE void startPairing(const QString &serverId);
    /// Trades the 6-digit `code` for this device's token.
    Q_INVOKABLE void pairWithCode(const QString &serverId, const QString &code);
    /// Uses a token made on the server for this device.
    Q_INVOKABLE void setToken(const QString &serverId, const QString &token);
    /// Checks the address and the token now.
    Q_INVOKABLE void testConnection(const QString &serverId);
    Q_INVOKABLE void setEnabled(const QString &serverId, bool enabled);
    /// Unpairs this device on the server when it answers, then forgets the
    /// server, its token, titles, artwork and their progress here.
    Q_INVOKABLE void removeServer(const QString &serverId);
    Q_INVOKABLE void clearMessage();
    /// The id of the server on `row`, empty past the end.
    Q_INVOKABLE QString idAt(int row) const;

    /// The enabled servers with a token, for the catalog worker.
    [[nodiscard]] QVector<RemoteEndpoint> endpoints() const;
    /// The ids of the enabled servers, whose titles the library shows.
    [[nodiscard]] QStringList enabledIds() const;
    [[nodiscard]] const ServerConfig *config(const QString &serverId) const;
    [[nodiscard]] QByteArray token(const QString &serverId) const;
    [[nodiscard]] State state(const QString &serverId) const;
    [[nodiscard]] QString displayName(const QString &serverId) const;
    /// Whether a title of `serverId` can be asked for now: enabled, paired,
    /// and online by its last sync or test, or still being checked.
    [[nodiscard]] bool reachable(const QString &serverId) const;
    /// How a sync of `serverId` ended (`RemoteSync::syncFinished`).
    void applySyncResult(const QString &serverId, const QVariantMap &result);

    /// The request timeout, shortened by tests.
    void setTimeoutForTest(int milliseconds) { m_timeoutMs = milliseconds; }

signals:
    void countChanged();
    void messageChanged();
    void busyChanged();
    void statusChanged();
    /// Servers were added, removed, paired or switched on or off: the
    /// library should be refreshed and synced.
    void serversChanged();
    /// The viewer removed `serverId`; its rows should go.
    void serverRemoved(QString serverId);
    /// A server was paired or removed, or refused this device or accepted
    /// it again.
    void pairingChanged();
    /// A paired server answered a test: its catalog should be synced now.
    void syncRequested();

private:
    void setMessage(const QString &message);
    void setState(const QString &serverId, const State &state);
    void beginRequest();
    void endRequest();
    [[nodiscard]] int rowOf(const QString &serverId) const;
    [[nodiscard]] QString deviceName() const;

    ServerStore *m_store;
    QNetworkAccessManager m_network;
    QHash<QString, State> m_states;
    // The number of each server's latest connection check.
    QHash<QString, quint64> m_checks;
    // The pairing each server started, for the claim.
    QHash<QString, QString> m_pairings;
    QString m_message;
    int m_busy{0};
    int m_timeoutMs{8'000};
};
