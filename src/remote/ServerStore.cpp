#include "remote/ServerStore.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <optional>

#include "support/Logging.hpp"

namespace
{
[[nodiscard]] QJsonObject readObject(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.exists()) {
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("Could not read %1.").arg(QFileInfo(path).fileName());
        return {};
    }
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        *error = QStringLiteral("%1 is damaged; it was left as it is.")
                     .arg(QFileInfo(path).fileName());
        return {};
    }
    return document.object();
}

/// Writes `object` atomically; `ownerOnly` makes the file readable by its
/// owner alone before any byte of it is visible under its name. On Windows
/// the mode bits map to nothing but read-only; there the file is private
/// because the per-user AppData folder it lives in is.
[[nodiscard]] bool writeObject(const QString &path, const QJsonObject &object, bool ownerOnly,
                               QString *error)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("Could not write %1.").arg(QFileInfo(path).fileName());
        return false;
    }
    if (ownerOnly) {
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        *error = QStringLiteral("Could not write %1.").arg(QFileInfo(path).fileName());
        return false;
    }
    if (ownerOnly) {
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    return true;
}
}

ServerStore::ServerStore(QString serversFile, QString tokensFile)
    : m_serversFile(std::move(serversFile)), m_tokensFile(std::move(tokensFile))
{
    load();
}

void ServerStore::load()
{
    const QJsonObject list = readObject(m_serversFile, &m_error);
    for (const QJsonValue &value : list.value(QLatin1String("servers")).toArray()) {
        const QJsonObject entry = value.toObject();
        ServerConfig config{.id = entry.value(QLatin1String("id")).toString(),
                            .name = entry.value(QLatin1String("name")).toString(),
                            .baseUrl = QUrl(entry.value(QLatin1String("url")).toString()),
                            .enabled = entry.value(QLatin1String("enabled")).toBool(true)};
        if (config.id.isEmpty() || !config.baseUrl.isValid()) {
            continue;
        }
        m_servers.push_back(config);
    }
    const QJsonObject tokens = readObject(m_tokensFile, &m_error);
    for (auto it = tokens.constBegin(); it != tokens.constEnd(); ++it) {
        const QByteArray token = it.value().toString().toUtf8();
        if (!token.isEmpty()) {
            m_tokens.insert(it.key(), token);
        }
    }
    if (!m_error.isEmpty()) {
        qCWarning(logRemote) << "media server list:" << m_error;
    }
}

const ServerConfig *ServerStore::server(const QString &id) const
{
    const auto match = std::find_if(m_servers.cbegin(), m_servers.cend(),
                                    [&id](const ServerConfig &config) { return config.id == id; });
    return match == m_servers.cend() ? nullptr : &*match;
}

bool ServerStore::put(const ServerConfig &config)
{
    const auto match = std::find_if(m_servers.begin(), m_servers.end(),
                                    [&config](const ServerConfig &stored) {
                                        return stored.id == config.id;
                                    });
    if (match == m_servers.end()) {
        m_servers.push_back(config);
    } else {
        *match = config;
    }
    return saveServers();
}

bool ServerStore::remove(const QString &id)
{
    m_servers.erase(std::remove_if(m_servers.begin(), m_servers.end(),
                                   [&id](const ServerConfig &config) { return config.id == id; }),
                    m_servers.end());
    const bool hadToken = m_tokens.remove(id) > 0;
    const bool listSaved = saveServers();
    return (!hadToken || saveTokens()) && listSaved;
}

QByteArray ServerStore::token(const QString &id) const
{
    return m_tokens.value(id);
}

bool ServerStore::setToken(const QString &id, const QByteArray &token)
{
    // A token that could not be saved is not used: the next start would not
    // have it, and the catalog's record of the server follows the token in use.
    const std::optional<QByteArray> before =
        m_tokens.contains(id) ? std::optional<QByteArray>(m_tokens.value(id)) : std::nullopt;
    if (token.isEmpty()) {
        m_tokens.remove(id);
    } else {
        m_tokens.insert(id, token);
    }
    if (saveTokens()) {
        return true;
    }
    if (before) {
        m_tokens.insert(id, *before);
    } else {
        m_tokens.remove(id);
    }
    return false;
}

bool ServerStore::saveServers()
{
    QJsonArray list;
    for (const ServerConfig &config : std::as_const(m_servers)) {
        list.append(QJsonObject{{QStringLiteral("id"), config.id},
                                {QStringLiteral("name"), config.name},
                                {QStringLiteral("url"), config.baseUrl.toString()},
                                {QStringLiteral("enabled"), config.enabled}});
    }
    m_error.clear();
    return writeObject(m_serversFile, QJsonObject{{QStringLiteral("servers"), list}}, false,
                       &m_error);
}

bool ServerStore::saveTokens()
{
    QJsonObject tokens;
    for (auto it = m_tokens.constBegin(); it != m_tokens.constEnd(); ++it) {
        tokens.insert(it.key(), QString::fromUtf8(it.value()));
    }
    m_error.clear();
    return writeObject(m_tokensFile, tokens, true, &m_error);
}
