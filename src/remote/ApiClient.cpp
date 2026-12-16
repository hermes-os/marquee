#include "remote/ApiClient.hpp"

#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

#include <memory>

#include "remote/MediaApi.hpp"

namespace remote
{
QJsonObject Reply::json() const
{
    return QJsonDocument::fromJson(body).object();
}

namespace
{
[[nodiscard]] QString networkErrorText(QNetworkReply::NetworkError error, bool timedOut)
{
    if (timedOut) {
        return QStringLiteral("The server did not answer in time.");
    }
    switch (error) {
    case QNetworkReply::ConnectionRefusedError:
        return QStringLiteral("The server refused the connection. Is it running?");
    case QNetworkReply::HostNotFoundError:
        return QStringLiteral("No server has that name. Check the address.");
    case QNetworkReply::TimeoutError:
    case QNetworkReply::OperationCanceledError:
        return QStringLiteral("The server did not answer in time.");
    case QNetworkReply::SslHandshakeFailedError:
        return QStringLiteral("The server's HTTPS certificate was not accepted.");
    case QNetworkReply::RemoteHostClosedError:
        return QStringLiteral("The server closed the connection.");
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::UnknownNetworkError:
        return QStringLiteral("The network is not available.");
    default:
        return QStringLiteral("The server could not be reached.");
    }
}
}

void send(QNetworkAccessManager &network, QObject *context, const Request &request,
          std::function<void(const Reply &)> done)
{
    QNetworkRequest outgoing(request.url);
    outgoing.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                          QNetworkRequest::ManualRedirectPolicy);
    outgoing.setTransferTimeout(request.timeoutMs);
    outgoing.setRawHeader("Accept", "application/json");
    outgoing.setRawHeader("User-Agent", "Marquee/" MARQUEE_VERSION);
    if (!request.token.isEmpty()) {
        outgoing.setRawHeader("Authorization", "Bearer " + request.token);
    }
    if (!request.profileId.isEmpty()) {
        outgoing.setRawHeader("X-Marquee-Profile", request.profileId.toUtf8());
    }
    if (!request.body.isEmpty() || request.verb == "POST" || request.verb == "PUT") {
        outgoing.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    }

    QNetworkReply *reply = network.sendCustomRequest(outgoing, request.verb, request.body);
    QPointer<QObject> guard(context);
    auto timedOut = std::make_shared<bool>(false);
    auto oversize = std::make_shared<bool>(false);
    // The transfer timeout watches for a stall; this bounds the whole
    // exchange, so a server that trickles bytes cannot hold a sync forever.
    auto *deadline = new QTimer(reply);
    deadline->setSingleShot(true);
    QObject::connect(deadline, &QTimer::timeout, reply, [reply, timedOut] {
        *timedOut = true;
        reply->abort();
    });
    deadline->start(request.timeoutMs * 3);
    const qint64 maxBytes = request.maxBytes;
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply,
                     [reply, maxBytes, oversize](qint64 received, qint64) {
                         if (received > maxBytes) {
                             *oversize = true;
                             reply->abort();
                         }
                     });
    QObject::connect(reply, &QNetworkReply::finished, reply,
                     [reply, guard, timedOut, oversize, maxBytes, done = std::move(done)] {
                         reply->deleteLater();
                         if (guard.isNull()) {
                             return;
                         }
                         Reply result;
                         result.status =
                             reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                         // An aborted reply is closed; reading it would warn.
                         if (reply->isOpen()) {
                             result.body = reply->readAll();
                         }
                         // Headers can arrive and the body not: the
                         // connection cut, or the deadline aborted a stalled
                         // transfer. The status then describes an answer that
                         // never arrived whole, so the reply is a network
                         // error like no answer at all, and its partial body
                         // is never read as the server's.
                         const bool success = result.status >= 200 && result.status < 300;
                         const bool transferFailed = *timedOut
                             || (success && reply->error() != QNetworkReply::NoError);
                         if (*oversize || result.body.size() > maxBytes) {
                             result.body.clear();
                             result.networkError = true;
                             result.status = 0;
                             result.error = QStringLiteral("The server's answer was too large.");
                         } else if (result.status == 0 || transferFailed) {
                             result.body.clear();
                             result.networkError = true;
                             result.status = 0;
                             result.error = networkErrorText(reply->error(), *timedOut);
                         } else if (result.status < 200 || result.status >= 300) {
                             result.error = errorMessage(result.body, result.status);
                         }
                         done(result);
                     });
}
}
