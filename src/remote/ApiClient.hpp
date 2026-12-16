#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include <functional>

class QNetworkAccessManager;
class QObject;

namespace remote
{
/// What one request to a media server came back with.
struct Reply
{
    /// The HTTP status; 0 when no answer arrived.
    int status{0};
    QByteArray body;
    /// No answer: refused, unreachable, timed out, TLS failed, cut off.
    bool networkError{false};
    /// A sentence for a person when the request did not succeed.
    QString error;

    [[nodiscard]] bool ok() const { return !networkError && status >= 200 && status < 300; }
    [[nodiscard]] QJsonObject json() const;
};

/// One request. The token travels only in the `Authorization` header: never
/// in the URL, never in a log line.
struct Request
{
    QByteArray verb{"GET"};
    QUrl url;
    QByteArray token{};
    QByteArray body{};
    /// The server profile the request acts for (`X-Marquee-Profile`).
    QString profileId{};
    /// The whole exchange must end within this, connecting included, so a
    /// dead tunnel costs this much and no more.
    int timeoutMs{10'000};
    /// A longer body is refused.
    qint64 maxBytes{64LL * 1024 * 1024};
};

/// Sends `request` on `network` and calls `done` once, on the thread that
/// owns `network`, unless `context` is gone by then. Never blocks: every
/// wait happens in Qt's network stack. Redirects are not followed, so a
/// token is never sent to an address the person did not enter.
void send(QNetworkAccessManager &network, QObject *context, const Request &request,
          std::function<void(const Reply &)> done);
}
