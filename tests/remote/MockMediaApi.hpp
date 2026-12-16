#pragma once

// An in-process `/api/v1` server for the desktop client's tests: real HTTP
// on a loopback port, served by the same small HTTP server marquee-server
// uses, answering the way docs/MEDIA_API_V1.md says (or, with `tapeMachine`
// set, the way Tape Machine's tape-machine-api crate spells the same
// contract). It holds a catalog, artwork, subtitles, story maps, profiles,
// watch state and a cloud queue in memory, and records every request so a
// test can say what the client asked and what it sent.

#include <QByteArray>
#include <QBuffer>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

#include <memory>

#include "server/HttpServer.hpp"

class MockMediaApi final
{
public:
    struct Logged
    {
        QByteArray method;
        QString path;
        QString query;
        QByteArray authorization;
        QByteArray profile;
        QByteArray body;
    };

    QByteArray token{"mq_test_token_4c1b7e2a9d"};
    QString pairingCode{QStringLiteral("482913")};
    bool tapeMachine{false};
    bool cloudLibrary{false};
    bool libraryAvailable{true};
    QString name{QStringLiteral("Test Server")};
    // Titles in the server's own JSON.
    QJsonArray titles;
    QStringList removed;
    int cursor{1};
    QJsonArray profiles;
    // Watch state per server profile id, keyed by title id.
    QHash<QString, QHash<QString, QJsonObject>> watch;
    QJsonArray searchResults;
    QJsonArray jobs;
    QJsonObject storyMap{{QStringLiteral("segments"), QJsonArray()}};
    // A real video every stream route serves, with Range; a few bytes of
    // filler while empty.
    QString streamFile;
    QList<Logged> log;

    MockMediaApi()
        : m_http(std::make_unique<server::HttpServer>(
              [this](const server::HttpRequest &request,
                     const std::shared_ptr<server::HttpExchange> &exchange) {
                  exchange->respond(handle(request));
              }))
    {
        profiles = QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("srv-main")},
                                          {QStringLiteral("name"), QStringLiteral("Main")},
                                          {QStringLiteral("maturity"), QStringLiteral("adult")},
                                          {QStringLiteral("maturity_level"), 3}}};
    }

    bool start(quint16 port = 0)
    {
        return m_http->listen(QHostAddress::LocalHost, port);
    }
    void stop() { m_http->close(); }
    [[nodiscard]] quint16 port() const { return m_http->port(); }
    [[nodiscard]] QString baseUrl() const
    {
        return QStringLiteral("http://127.0.0.1:%1").arg(port());
    }

    [[nodiscard]] static QByteArray png()
    {
        QImage image(32, 48, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return bytes;
    }

    /// A movie in Marquee's dialect (or Tape Machine's).
    [[nodiscard]] QJsonObject movie(const QString &id, const QString &title, int year,
                                    const QString &maturity = QStringLiteral("adult"),
                                    const QString &certification = QString()) const
    {
        QJsonObject object{{QStringLiteral("id"), id},
                           {QStringLiteral("kind"), QStringLiteral("movie")},
                           {QStringLiteral("title"), title},
                           {QStringLiteral("sort_title"), title},
                           {QStringLiteral("year"), year},
                           {QStringLiteral("genres"), QJsonArray{QStringLiteral("Drama")}},
                           {QStringLiteral("maturity"), maturity},
                           {QStringLiteral("story"), false},
                           {QStringLiteral("artwork"),
                            QJsonObject{{QStringLiteral("poster"), true},
                                        {QStringLiteral("fanart"), true},
                                        {QStringLiteral("thumb"), false}}}};
        if (!certification.isEmpty()) {
            object.insert(QStringLiteral("certification"), certification);
        }
        if (tapeMachine) {
            object.insert(QStringLiteral("size_bytes"), 1234567);
            object.insert(QStringLiteral("modified_at"), QStringLiteral("2026-11-01T10:00:00Z"));
        } else {
            static const QHash<QString, int> levels{{QStringLiteral("kids"), 0},
                                                    {QStringLiteral("family"), 1},
                                                    {QStringLiteral("teen"), 2},
                                                    {QStringLiteral("adult"), 3}};
            object.insert(QStringLiteral("maturity_level"), levels.value(maturity, 3));
            object.insert(QStringLiteral("size"), 1234567);
            object.insert(QStringLiteral("duration_ms"), 5'400'000);
            object.insert(QStringLiteral("added_at"), QStringLiteral("2026-11-01T10:00:00.000Z"));
            object.insert(QStringLiteral("overview"), QStringLiteral("A film for the tests."));
            object.insert(QStringLiteral("direct_play"), true);
        }
        return object;
    }

    [[nodiscard]] QJsonObject episode(const QString &id, const QString &show, int season,
                                      int number, const QString &episodeTitle) const
    {
        QJsonObject object{{QStringLiteral("id"), id},
                           {QStringLiteral("kind"), QStringLiteral("episode")},
                           {QStringLiteral("season"), season},
                           {QStringLiteral("episode"), number},
                           {QStringLiteral("episode_title"), episodeTitle},
                           {QStringLiteral("genres"), QJsonArray{QStringLiteral("Comedy")}},
                           {QStringLiteral("certification"), QStringLiteral("TV-PG")},
                           {QStringLiteral("maturity"), QStringLiteral("teen")},
                           {QStringLiteral("artwork"),
                            QJsonObject{{QStringLiteral("poster"), true},
                                        {QStringLiteral("fanart"), false},
                                        {QStringLiteral("thumb"), true}}}};
        if (tapeMachine) {
            object.insert(QStringLiteral("title"), episodeTitle);
            object.insert(QStringLiteral("show"),
                          QJsonObject{{QStringLiteral("id"), QStringLiteral("s-") + show},
                                      {QStringLiteral("name"), show},
                                      {QStringLiteral("year"), 2010}});
        } else {
            object.insert(QStringLiteral("title"), show);
            object.insert(QStringLiteral("show_id"), QStringLiteral("s-1"));
            object.insert(QStringLiteral("show_title"), show);
            object.insert(QStringLiteral("maturity_level"), 2);
        }
        return object;
    }

    [[nodiscard]] QList<Logged> requests(const QString &path) const
    {
        QList<Logged> matched;
        for (const Logged &entry : log) {
            if (entry.path == path) {
                matched.push_back(entry);
            }
        }
        return matched;
    }

private:
    [[nodiscard]] static server::HttpResponse json(int status, const QJsonObject &object)
    {
        return server::HttpResponse::json(status, QJsonDocument(object).toJson(QJsonDocument::Compact));
    }

    [[nodiscard]] server::HttpResponse error(int status, const QString &code,
                                             const QString &message) const
    {
        if (tapeMachine) {
            return json(status, QJsonObject{{QStringLiteral("error"),
                                             QJsonObject{{QStringLiteral("code"), code},
                                                         {QStringLiteral("message"), message}}}});
        }
        return json(status, QJsonObject{{QStringLiteral("error"), code},
                                        {QStringLiteral("message"), message}});
    }

    server::HttpResponse handle(const server::HttpRequest &request)
    {
        log.push_back(Logged{.method = request.method,
                             .path = request.path,
                             .query = request.query.toString(),
                             .authorization = request.header("authorization"),
                             .profile = request.header("x-marquee-profile"),
                             .body = request.body});
        const QString prefix = QStringLiteral("/api/v1/");
        if (!request.path.startsWith(prefix)) {
            return error(404, QStringLiteral("not_found"), QStringLiteral("Nothing here."));
        }
        const QStringList parts = request.path.mid(prefix.size()).split(QLatin1Char('/'));
        const QByteArray method = request.method;
        const QString head = parts.value(0);

        if (head == QLatin1String("health")) {
            return json(200, QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                                         {QStringLiteral("server"), kind()}});
        }
        if (head == QLatin1String("pair") && parts.value(1) == QLatin1String("start")) {
            if (tapeMachine && request.header("authorization") != "Bearer " + token) {
                return error(401, QStringLiteral("unauthorized"), QStringLiteral("Sign in."));
            }
            return json(200, QJsonObject{{QStringLiteral("pairing_id"), QStringLiteral("p-1")},
                                         {QStringLiteral("expires_in"), 300},
                                         {QStringLiteral("approval"),
                                          QStringLiteral("server-console")}});
        }
        if (head == QLatin1String("pair") && parts.value(1) == QLatin1String("claim")) {
            const QJsonObject body = QJsonDocument::fromJson(request.body).object();
            if (body.value(QLatin1String("code")).toString() != pairingCode) {
                return error(401, QStringLiteral("wrong_code"),
                             QStringLiteral("That code is not right."));
            }
            return json(200, QJsonObject{{QStringLiteral("token"), QString::fromUtf8(token)},
                                         {QStringLiteral("token_type"), QStringLiteral("Bearer")},
                                         {QStringLiteral("device_id"), QStringLiteral("d-1")}});
        }

        if (!server::constantTimeEquals(request.header("authorization"), "Bearer " + token)) {
            return error(401, QStringLiteral("unauthorized"), QStringLiteral("Pair first."));
        }

        if (head == QLatin1String("capabilities")) {
            QJsonObject object{{QStringLiteral("name"), name},
                               {QStringLiteral("version"), QStringLiteral("9.9")},
                               {QStringLiteral("hls"), true},
                               {QStringLiteral("cloud_library"), cloudLibrary}};
            if (tapeMachine) {
                object.insert(QStringLiteral("server"), kind());
                object.insert(QStringLiteral("scope"),
                              QJsonObject{{QStringLiteral("kind"), QStringLiteral("admin")},
                                          {QStringLiteral("restricted"), false},
                                          {QStringLiteral("cloud"), true}});
            } else {
                object.insert(QStringLiteral("server"), kind());
                object.insert(QStringLiteral("kind"), kind());
                object.insert(QStringLiteral("scope"), QStringLiteral("full"));
            }
            return json(200, object);
        }
        if (head == QLatin1String("catalog")) {
            const QString asked = request.query.queryItemValue(QStringLiteral("cursor"));
            const bool delta = !asked.isEmpty() && asked == QString::number(cursor - 1);
            QJsonObject object{{QStringLiteral("cursor"), QString::number(cursor)},
                               {QStringLiteral("full"), !delta},
                               {QStringLiteral("titles"), titles},
                               {QStringLiteral("removed"),
                                delta ? QJsonArray::fromStringList(removed) : QJsonArray()}};
            if (tapeMachine) {
                object.insert(QStringLiteral("library_available"), libraryAvailable);
            } else {
                object.insert(QStringLiteral("unavailable_sources"), libraryAvailable ? 0 : 1);
                if (!libraryAvailable) {
                    object.insert(QStringLiteral("library_available"), false);
                }
            }
            return json(200, object);
        }
        if (head == QLatin1String("artwork")) {
            return server::HttpResponse::bytes(200, png(), "image/png");
        }
        if (head == QLatin1String("story")) {
            return json(200, storyMap);
        }
        if (head == QLatin1String("subtitles") && parts.size() == 2) {
            QJsonObject track{{QStringLiteral("language"), QStringLiteral("en")},
                              {QStringLiteral("label"), QStringLiteral("English")},
                              {QStringLiteral("format"), QStringLiteral("srt")}};
            if (tapeMachine) {
                track.insert(QStringLiteral("id"), QStringLiteral("en-1"));
            } else {
                track.insert(QStringLiteral("index"), 0);
            }
            return json(200, QJsonObject{{QStringLiteral("subtitles"), QJsonArray{track}}});
        }
        if (head == QLatin1String("subtitles") && parts.size() == 3) {
            return server::HttpResponse::bytes(
                200, "1\n00:00:00,000 --> 00:00:02,000\nHello\n", "application/x-subrip");
        }
        if (head == QLatin1String("profiles") && parts.size() == 1) {
            return json(200, QJsonObject{{QStringLiteral("profiles"), profiles}});
        }
        if (head == QLatin1String("profiles") && parts.value(2) == QLatin1String("watch-state")) {
            const QString profileId = parts.value(1);
            if (method == "GET") {
                QJsonArray entries;
                for (const QJsonObject &entry : std::as_const(watch[profileId])) {
                    entries.append(entry);
                }
                return json(200, QJsonObject{{QStringLiteral("profile_id"), profileId},
                                             {QStringLiteral("entries"), entries}});
            }
            QJsonArray applied;
            const QJsonArray sent =
                QJsonDocument::fromJson(request.body).object().value(QLatin1String("entries")).toArray();
            for (const QJsonValue &value : sent) {
                QJsonObject entry = value.toObject();
                const QString id = tapeMachine ? entry.value(QLatin1String("title_id")).toString()
                                               : entry.value(QLatin1String("id")).toString();
                const QJsonObject stored = watch[profileId].value(id);
                if (stored.isEmpty()
                    || entry.value(QLatin1String("updated_at")).toString()
                           > stored.value(QLatin1String("updated_at")).toString()) {
                    watch[profileId].insert(id, entry);
                    applied.append(id);
                }
            }
            return json(200, QJsonObject{{QStringLiteral("applied"), applied}});
        }
        if (head == QLatin1String("devices")) {
            return json(200, QJsonObject{{QStringLiteral("removed"), true}});
        }
        if (head == QLatin1String("stream")) {
            if (!streamFile.isEmpty()) {
                return server::HttpResponse::fromFile(request, streamFile, "video/mp4", "no-store");
            }
            return server::HttpResponse::bytes(200, QByteArray(1024, 'x'), "video/mp4");
        }
        if (head == QLatin1String("cloud")) {
            if (!cloudLibrary) {
                return error(404, QStringLiteral("cloud_library_unavailable"),
                             QStringLiteral("No cloud library here."));
            }
            if (parts.value(1) == QLatin1String("search")) {
                return json(200, QJsonObject{{QStringLiteral("kind"),
                                              request.query.queryItemValue(QStringLiteral("kind"))},
                                             {QStringLiteral("results"), searchResults}});
            }
            if (parts.value(1) == QLatin1String("requests")) {
                const QJsonObject asked = QJsonDocument::fromJson(request.body).object();
                const QJsonObject job{{QStringLiteral("id"),
                                       QStringLiteral("job-%1").arg(jobs.size() + 1)},
                                      {QStringLiteral("title"),
                                       asked.value(QLatin1String("title")).toString()},
                                      {QStringLiteral("state"), QStringLiteral("queued")},
                                      {QStringLiteral("active"), true},
                                      {QStringLiteral("progress"), 0.0}};
                jobs.prepend(job);
                return json(202, QJsonObject{{QStringLiteral("job"), job}});
            }
            if (parts.value(1) == QLatin1String("jobs") && parts.size() == 2) {
                return json(200, QJsonObject{{QStringLiteral("jobs"), jobs}});
            }
            if (parts.value(1) == QLatin1String("jobs") && method == "DELETE") {
                for (qsizetype index = 0; index < jobs.size(); ++index) {
                    QJsonObject job = jobs.at(index).toObject();
                    if (job.value(QLatin1String("id")).toString() == parts.value(2)) {
                        job.insert(QStringLiteral("state"), QStringLiteral("cancelled"));
                        job.insert(QStringLiteral("active"), false);
                        jobs.replace(index, job);
                        return json(200, QJsonObject{{QStringLiteral("job"), job}});
                    }
                }
                return error(404, QStringLiteral("not_found"), QStringLiteral("No such job."));
            }
        }
        return error(404, QStringLiteral("not_found"), QStringLiteral("Nothing here."));
    }

    [[nodiscard]] QString kind() const
    {
        return tapeMachine ? QStringLiteral("tape-machine") : QStringLiteral("marquee-server");
    }

    std::unique_ptr<server::HttpServer> m_http;
};

/// A server that accepts connections and never answers: a tunnel whose far
/// end is gone.
class SilentServer final
{
public:
    SilentServer()
    {
        QObject::connect(&m_listener, &QTcpServer::newConnection, &m_listener, [this] {
            while (QTcpSocket *socket = m_listener.nextPendingConnection()) {
                m_held.push_back(socket);
            }
        });
    }
    bool start() { return m_listener.listen(QHostAddress::LocalHost, 0); }
    [[nodiscard]] QString baseUrl() const
    {
        return QStringLiteral("http://127.0.0.1:%1").arg(m_listener.serverPort());
    }

private:
    QTcpServer m_listener;
    QList<QTcpSocket *> m_held;
};
