#include "remote/RemoteServers.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSysInfo>
#include <QUuid>

#include <algorithm>

#include "remote/ApiClient.hpp"
#include "remote/MediaApi.hpp"
#include "support/Logging.hpp"

namespace
{
[[nodiscard]] QString kindLabel(const QString &kind)
{
    if (kind == QLatin1String("tape-machine")) {
        return QStringLiteral("Tape Machine");
    }
    if (kind == QLatin1String("marquee-server")) {
        return QStringLiteral("Marquee server");
    }
    return kind.isEmpty() ? QStringLiteral("Media server") : kind;
}

/// A health answer names its server; a capabilities answer must read as
/// one. Anything else at the address (a tunnel's sign-in page, another
/// service) is not a media server, whatever its status.
[[nodiscard]] bool answersAsMediaServer(const QJsonObject &answer, bool paired)
{
    if (paired) {
        return remote::parseCapabilities(answer).has_value();
    }
    return !answer.value(QLatin1String("server")).toString().trimmed().isEmpty();
}

[[nodiscard]] QString onlineText(const RemoteServers::State &state)
{
    QString text = QStringLiteral("Connected · %1").arg(kindLabel(state.kind));
    if (state.cloudLibrary && !state.restricted) {
        text += QStringLiteral(" · Cloud Library");
    }
    return text;
}
}

RemoteServers::RemoteServers(ServerStore *store, QObject *parent)
    : QAbstractListModel(parent), m_store(store)
{
    for (const ServerConfig &config : m_store->servers()) {
        State state;
        if (!config.enabled) {
            state.status = QStringLiteral("disabled");
            state.statusText = QStringLiteral("Off");
        } else if (m_store->token(config.id).isEmpty()) {
            state.status = QStringLiteral("unpaired");
            state.statusText = QStringLiteral("Not paired yet. Pair it with a code or a token.");
        } else {
            state.statusText = QStringLiteral("Checking…");
        }
        m_states.insert(config.id, state);
    }
    connect(this, &RemoteServers::serversChanged, this, &RemoteServers::pairingChanged);
    connect(this, &RemoteServers::statusChanged, this, &RemoteServers::pairingChanged);
}

int RemoteServers::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_store->servers().size());
}

QVariant RemoteServers::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
        return {};
    }
    const ServerConfig &config = m_store->servers().at(index.row());
    const State state = m_states.value(config.id);
    switch (role) {
    case ServerIdRole:
        return config.id;
    case NameRole:
    case Qt::DisplayRole:
        return config.name;
    case AddressRole:
        return config.baseUrl.toString();
    case EnabledRole:
        return config.enabled;
    case PairedRole:
        return !m_store->token(config.id).isEmpty();
    case StatusRole:
        return state.status;
    case StatusTextRole:
        return state.statusText;
    case KindRole:
        return state.kind;
    case CloudLibraryRole:
        return state.cloudLibrary && !state.restricted;
    default:
        return {};
    }
}

QHash<int, QByteArray> RemoteServers::roleNames() const
{
    return {{ServerIdRole, "serverId"}, {NameRole, "name"},
            {AddressRole, "address"},   {EnabledRole, "serverEnabled"},
            {PairedRole, "paired"},     {StatusRole, "status"},
            {StatusTextRole, "statusText"}, {KindRole, "kind"},
            {CloudLibraryRole, "cloudLibrary"}};
}

bool RemoteServers::anyPaired() const
{
    const QVector<ServerConfig> &servers = m_store->servers();
    return std::any_of(servers.cbegin(), servers.cend(), [this](const ServerConfig &server) {
        return !m_store->token(server.id).isEmpty() && !m_states.value(server.id).refused;
    });
}

QString RemoteServers::pairingNeeded(const QString &serverId) const
{
    if (config(serverId) == nullptr) {
        return {};
    }
    if (m_store->token(serverId).isEmpty()) {
        return QStringLiteral("Not paired yet. Pair it with a code or a token.");
    }
    if (m_states.value(serverId).refused) {
        return QStringLiteral("The server no longer accepts this device. Pair it again.");
    }
    return {};
}

QHash<QString, QByteArray> RemoteServers::tokens() const
{
    QHash<QString, QByteArray> tokens;
    for (const ServerConfig &config : m_store->servers()) {
        if (const QByteArray token = m_store->token(config.id); !token.isEmpty()) {
            tokens.insert(config.id, token);
        }
    }
    return tokens;
}

QStringList RemoteServers::unreachableNames() const
{
    QStringList names;
    for (const ServerConfig &config : m_store->servers()) {
        // One that needs pairing is named for that, which an answer would
        // not change.
        if (config.enabled && m_states.value(config.id).status == QLatin1String("unreachable")
            && pairingNeeded(config.id).isEmpty()) {
            names.push_back(config.name);
        }
    }
    return names;
}

QString RemoteServers::addServer(const QString &address, const QString &name)
{
    QString error;
    const QUrl url = remote::normalizeBaseUrl(address, &error);
    if (!url.isValid()) {
        setMessage(error);
        return {};
    }
    const bool known = std::any_of(m_store->servers().cbegin(), m_store->servers().cend(),
                                   [&url](const ServerConfig &config) {
                                       return config.baseUrl == url;
                                   });
    if (known) {
        setMessage(QStringLiteral("That server is already added."));
        return {};
    }
    const QString trimmed = name.trimmed();
    const ServerConfig config{.id = QUuid::createUuid().toString(QUuid::WithoutBraces),
                              .name = trimmed.isEmpty() ? url.host() : trimmed.left(60),
                              .baseUrl = url,
                              .enabled = true};
    const int row = rowCount();
    beginInsertRows(QModelIndex(), row, row);
    const bool saved = m_store->put(config);
    m_states.insert(config.id, State{.status = QStringLiteral("unpaired"),
                                     .statusText = QStringLiteral("Checking…")});
    endInsertRows();
    emit countChanged();
    if (!saved) {
        setMessage(m_store->error());
    } else {
        setMessage(QStringLiteral("Added %1. Pair it with a code or a token.").arg(config.name));
    }
    testConnection(config.id);
    emit serversChanged();
    return config.id;
}

void RemoteServers::startPairing(const QString &serverId)
{
    const ServerConfig *server = config(serverId);
    if (server == nullptr) {
        return;
    }
    beginRequest();
    const QJsonObject body{{QStringLiteral("device_name"), deviceName()},
                           {QStringLiteral("scope"), QStringLiteral("full")}};
    remote::send(m_network, this,
                 remote::Request{.verb = "POST",
                                 .url = remote::apiUrl(server->baseUrl, QStringLiteral("pair/start")),
                                 .body = QJsonDocument(body).toJson(QJsonDocument::Compact),
                                 .timeoutMs = m_timeoutMs},
                 [this, serverId](const remote::Reply &reply) {
                     endRequest();
                     if (reply.ok()) {
                         m_pairings.insert(serverId,
                                           reply.json().value(QLatin1String("pairing_id")).toString());
                         setMessage(QStringLiteral(
                             "Enter the 6-digit code the server shows on its console."));
                     } else if (reply.status == 401 || reply.status == 403) {
                         setMessage(QStringLiteral(
                             "This server makes pairing codes on its own console. Make one there "
                             "for this device, then enter it here."));
                     } else {
                         setMessage(reply.error);
                     }
                 });
}

void RemoteServers::pairWithCode(const QString &serverId, const QString &code)
{
    const ServerConfig *server = config(serverId);
    if (server == nullptr) {
        return;
    }
    const QString digits = code.trimmed();
    static const QRegularExpression sixDigits(QStringLiteral("^[0-9]{6}$"));
    if (!sixDigits.match(digits).hasMatch()) {
        setMessage(QStringLiteral("A pairing code is 6 digits."));
        return;
    }
    QJsonObject body{{QStringLiteral("code"), digits},
                     {QStringLiteral("device_name"), deviceName()}};
    if (const QString pairing = m_pairings.value(serverId); !pairing.isEmpty()) {
        body.insert(QStringLiteral("pairing_id"), pairing);
    }
    beginRequest();
    remote::send(m_network, this,
                 remote::Request{.verb = "POST",
                                 .url = remote::apiUrl(server->baseUrl, QStringLiteral("pair/claim")),
                                 .body = QJsonDocument(body).toJson(QJsonDocument::Compact),
                                 .timeoutMs = m_timeoutMs},
                 [this, serverId](const remote::Reply &reply) {
                     endRequest();
                     const QByteArray token =
                         reply.json().value(QLatin1String("token")).toString().toUtf8();
                     if (!reply.ok() || token.isEmpty()) {
                         setMessage(reply.ok() ? QStringLiteral("The server sent no token.")
                                               : reply.error);
                         return;
                     }
                     m_pairings.remove(serverId);
                     if (!m_store->setToken(serverId, token)) {
                         setMessage(m_store->error());
                         return;
                     }
                     m_states[serverId].refused = false;
                     setMessage(QStringLiteral("Paired with %1.").arg(displayName(serverId)));
                     testConnection(serverId);
                     emit serversChanged();
                 });
}

void RemoteServers::setToken(const QString &serverId, const QString &token)
{
    if (config(serverId) == nullptr) {
        return;
    }
    const QString trimmed = token.trimmed();
    static const QRegularExpression printable(QStringLiteral("^[\\x21-\\x7E]{8,512}$"));
    if (!printable.match(trimmed).hasMatch()) {
        setMessage(QStringLiteral("That does not look like a token."));
        return;
    }
    if (!m_store->setToken(serverId, trimmed.toUtf8())) {
        setMessage(m_store->error());
        return;
    }
    m_states[serverId].refused = false;
    setMessage(QStringLiteral("Token saved for %1.").arg(displayName(serverId)));
    testConnection(serverId);
    emit serversChanged();
}

void RemoteServers::testConnection(const QString &serverId)
{
    const ServerConfig *server = config(serverId);
    if (server == nullptr) {
        return;
    }
    State state = m_states.value(serverId);
    state.status = QStringLiteral("checking");
    state.statusText = QStringLiteral("Checking…");
    setState(serverId, state);
    const QByteArray token = m_store->token(serverId);
    const bool paired = !token.isEmpty();
    // Only the latest check of a server says what it is: an earlier one, made
    // before a token was entered or the server switched back on, can answer
    // after it.
    const quint64 check = ++m_checks[serverId];
    beginRequest();
    remote::send(
        m_network, this,
        remote::Request{.verb = "GET",
                        .url = remote::apiUrl(server->baseUrl, paired ? QStringLiteral("capabilities")
                                                                      : QStringLiteral("health")),
                        .token = token,
                        .timeoutMs = m_timeoutMs},
        [this, serverId, paired, check](const remote::Reply &reply) {
            endRequest();
            const ServerConfig *current = config(serverId);
            if (current == nullptr || m_checks.value(serverId) != check) {
                return;
            }
            State next = m_states.value(serverId);
            if (reply.networkError) {
                next.status = QStringLiteral("unreachable");
                next.statusText = reply.error;
            } else if (reply.ok() && !answersAsMediaServer(reply.json(), paired)) {
                next.status = QStringLiteral("error");
                next.statusText = QStringLiteral("The address answers, but not as a media server.");
            } else if (!paired && reply.ok()) {
                next.status = QStringLiteral("unpaired");
                next.statusText = QStringLiteral("Answers. Pair it with a code or a token.");
                next.kind = reply.json().value(QLatin1String("server")).toString();
            } else if (reply.status == 401) {
                next.status = QStringLiteral("unpaired");
                next.statusText = QStringLiteral("The server no longer accepts this device. Pair it again.");
                next.refused = true;
            } else if (!reply.ok()) {
                next.status = QStringLiteral("error");
                next.statusText = reply.error;
            } else {
                const remote::Capabilities capabilities = *remote::parseCapabilities(reply.json());
                next.refused = false;
                next.status = QStringLiteral("online");
                next.kind = capabilities.kind;
                next.cloudLibrary = capabilities.cloudLibrary;
                next.restricted = capabilities.restricted;
                next.statusText = onlineText(next);
            }
            if (!current->enabled) {
                next.status = QStringLiteral("disabled");
                next.statusText = QStringLiteral("Off");
            }
            setState(serverId, next);
            if (next.status == QLatin1String("online")) {
                emit syncRequested();
            }
        });
}

void RemoteServers::setEnabled(const QString &serverId, bool enabled)
{
    const ServerConfig *server = config(serverId);
    if (server == nullptr || server->enabled == enabled) {
        return;
    }
    ServerConfig changed = *server;
    changed.enabled = enabled;
    if (!m_store->put(changed)) {
        setMessage(m_store->error());
    }
    if (enabled) {
        testConnection(serverId);
    } else {
        State state = m_states.value(serverId);
        state.status = QStringLiteral("disabled");
        state.statusText = QStringLiteral("Off");
        setState(serverId, state);
    }
    emit serversChanged();
}

void RemoteServers::removeServer(const QString &serverId)
{
    const int row = rowOf(serverId);
    if (row < 0) {
        return;
    }
    const ServerConfig removed = m_store->servers().at(row);
    // The server forgets this device too, when it answers; the token is
    // gone from this machine either way.
    if (const QByteArray token = m_store->token(serverId); !token.isEmpty()) {
        remote::send(m_network, this,
                     remote::Request{.verb = "DELETE",
                                     .url = remote::apiUrl(removed.baseUrl,
                                                           QStringLiteral("devices/self")),
                                     .token = token,
                                     .timeoutMs = m_timeoutMs},
                     [](const remote::Reply &) {});
    }
    beginRemoveRows(QModelIndex(), row, row);
    const bool saved = m_store->remove(serverId);
    m_states.remove(serverId);
    m_checks.remove(serverId);
    m_pairings.remove(serverId);
    endRemoveRows();
    emit countChanged();
    emit statusChanged();
    setMessage(saved ? QStringLiteral("Removed %1.").arg(removed.name) : m_store->error());
    emit serverRemoved(serverId);
    emit serversChanged();
}

void RemoteServers::clearMessage()
{
    setMessage(QString());
}

QString RemoteServers::idAt(int row) const
{
    return row >= 0 && row < rowCount() ? m_store->servers().at(row).id : QString();
}

QVector<RemoteEndpoint> RemoteServers::endpoints() const
{
    QVector<RemoteEndpoint> endpoints;
    for (const ServerConfig &config : m_store->servers()) {
        const QByteArray token = m_store->token(config.id);
        if (config.enabled && !token.isEmpty()) {
            endpoints.push_back(
                RemoteEndpoint{.serverId = config.id, .baseUrl = config.baseUrl, .token = token});
        }
    }
    return endpoints;
}

QStringList RemoteServers::enabledIds() const
{
    QStringList ids;
    for (const ServerConfig &config : m_store->servers()) {
        if (config.enabled) {
            ids.push_back(config.id);
        }
    }
    return ids;
}

const ServerConfig *RemoteServers::config(const QString &serverId) const
{
    return m_store->server(serverId);
}

QByteArray RemoteServers::token(const QString &serverId) const
{
    return m_store->token(serverId);
}

RemoteServers::State RemoteServers::state(const QString &serverId) const
{
    return m_states.value(serverId);
}

QString RemoteServers::displayName(const QString &serverId) const
{
    const ServerConfig *server = config(serverId);
    return server == nullptr ? QStringLiteral("The media server") : server->name;
}

bool RemoteServers::reachable(const QString &serverId) const
{
    const ServerConfig *server = config(serverId);
    if (server == nullptr || !server->enabled || m_store->token(serverId).isEmpty()) {
        return false;
    }
    const QString status = m_states.value(serverId).status;
    // Before the first check has answered, a play request is let through:
    // the player reports a failure without waiting on the GUI thread.
    return status == QLatin1String("online") || status == QLatin1String("checking");
}

void RemoteServers::applySyncResult(const QString &serverId, const QVariantMap &result)
{
    const ServerConfig *server = config(serverId);
    if (server == nullptr) {
        return;
    }
    State next = m_states.value(serverId);
    const bool answered = result.value(QStringLiteral("reachable")).toBool();
    const int status = result.value(QStringLiteral("status")).toInt();
    const QString message = result.value(QStringLiteral("message")).toString();
    if (result.value(QStringLiteral("notAMediaServer")).toBool()) {
        // As a test reads it: something is at the address, so the network
        // is not the trouble, and Settings says so.
        next.status = QStringLiteral("error");
        next.statusText = message;
    } else if (!answered) {
        next.status = QStringLiteral("unreachable");
        next.statusText = QStringLiteral("Unreachable: %1 Its titles stay in your library.")
                              .arg(message.isEmpty() ? QStringLiteral("no answer.") : message);
    } else if (status == 401) {
        next.status = QStringLiteral("unpaired");
        next.statusText = QStringLiteral("The server no longer accepts this device. Pair it again.");
        next.refused = true;
    } else if (status >= 300) {
        // A redirect too, as a test reads it: the sync followed none.
        next.status = QStringLiteral("error");
        next.statusText = message;
    } else {
        next.refused = false;
        next.status = QStringLiteral("online");
        next.kind = result.value(QStringLiteral("kind")).toString();
        next.cloudLibrary = result.value(QStringLiteral("cloudLibrary")).toBool();
        next.restricted = result.value(QStringLiteral("restricted")).toBool();
        next.syncedAt = QDateTime::currentDateTimeUtc();
        next.statusText = onlineText(next);
        if (!message.isEmpty()) {
            next.statusText += QStringLiteral(" · ") + message;
        }
    }
    if (!server->enabled) {
        next.status = QStringLiteral("disabled");
        next.statusText = QStringLiteral("Off");
    }
    setState(serverId, next);
}

void RemoteServers::setMessage(const QString &message)
{
    if (m_message == message) {
        return;
    }
    m_message = message;
    emit messageChanged();
}

void RemoteServers::setState(const QString &serverId, const State &state)
{
    m_states.insert(serverId, state);
    if (const int row = rowOf(serverId); row >= 0) {
        emit dataChanged(index(row), index(row));
    }
    emit statusChanged();
}

void RemoteServers::beginRequest()
{
    if (m_busy++ == 0) {
        emit busyChanged();
    }
}

void RemoteServers::endRequest()
{
    if (m_busy > 0 && --m_busy == 0) {
        emit busyChanged();
    }
}

int RemoteServers::rowOf(const QString &serverId) const
{
    const QVector<ServerConfig> &servers = m_store->servers();
    for (qsizetype row = 0; row < servers.size(); ++row) {
        if (servers.at(row).id == serverId) {
            return static_cast<int>(row);
        }
    }
    return -1;
}

QString RemoteServers::deviceName() const
{
    QString host = QSysInfo::machineHostName().left(40);
    return host.isEmpty() ? QStringLiteral("Marquee") : QStringLiteral("Marquee on %1").arg(host);
}
