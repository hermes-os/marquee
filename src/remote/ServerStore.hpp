#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QUrl>
#include <QVector>

/// One media server the viewer added in Settings.
struct ServerConfig
{
    /// Generated when the server is added; the catalog keys its titles on it,
    /// so a new address for the same server keeps them.
    QString id;
    QString name;
    QUrl baseUrl;
    bool enabled{true};
};

/// The media servers and their tokens on disk. The list (`servers.json`)
/// holds addresses and names only; tokens live in their own file
/// (`server-tokens.json`), written for the owner alone, so neither the
/// settings, the catalog nor any log line ever holds one. Small files, read
/// once at startup and written on each change, on the GUI thread like the
/// settings file.
class ServerStore final
{
public:
    ServerStore(QString serversFile, QString tokensFile);

    [[nodiscard]] const QVector<ServerConfig> &servers() const { return m_servers; }
    [[nodiscard]] const ServerConfig *server(const QString &id) const;
    /// Adds or replaces the server with `config.id`. Returns false with
    /// `error()` set when the list could not be written.
    bool put(const ServerConfig &config);
    bool remove(const QString &id);

    [[nodiscard]] QByteArray token(const QString &id) const;
    bool setToken(const QString &id, const QByteArray &token);

    /// Why the last read or write failed; empty when it did not.
    [[nodiscard]] QString error() const { return m_error; }

private:
    void load();
    bool saveServers();
    bool saveTokens();

    QString m_serversFile;
    QString m_tokensFile;
    QVector<ServerConfig> m_servers;
    QHash<QString, QByteArray> m_tokens;
    QString m_error;
};
