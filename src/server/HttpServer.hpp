#pragma once

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QTcpServer>
#include <QUrlQuery>

#include <functional>
#include <memory>

class QIODevice;
class QTcpSocket;

namespace server
{

/// One parsed HTTP/1.1 request. Header names are lower case.
struct HttpRequest
{
    QByteArray method;
    /// The percent-decoded path without its query string.
    QString path;
    QUrlQuery query;
    QHash<QByteArray, QByteArray> headers;
    QByteArray body;
    QHostAddress peer;

    [[nodiscard]] QByteArray header(const QByteArray &lowerCaseName) const
    {
        return headers.value(lowerCaseName);
    }
};

/// An entity of unknown length, produced while it is sent (an encoder's
/// output). The connection sends it with chunked transfer coding and reads
/// only when the socket has room, so a client that stops reading stops the
/// producer too. The connection owns it; dropping it ends the producer.
class BodyStream : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    /// Up to `maximum` of the bytes that are ready now.
    virtual QByteArray read(qint64 maximum) = 0;
    [[nodiscard]] virtual qint64 bytesReady() const = 0;
    /// True once the producer finished cleanly and every byte was read.
    [[nodiscard]] virtual bool atEnd() const = 0;

signals:
    /// More bytes are ready, or the end was reached.
    void readyRead();
    /// The producer broke off. The connection closes without the last
    /// chunk, so the client sees a cut body rather than a short one.
    void failed();
};

/// What a handler answers. Either `body` holds the whole entity, `file`
/// streams `length` bytes from `offset` of an open device, so a film is never
/// read into memory, or `stream` produces an entity of unknown length.
struct HttpResponse
{
    int status{200};
    QList<QPair<QByteArray, QByteArray>> headers;
    QByteArray body;
    std::shared_ptr<QIODevice> file;
    qint64 offset{0};
    qint64 length{0};
    std::shared_ptr<BodyStream> stream;
    /// A HEAD answer: the headers of the GET, no entity.
    bool headOnly{false};

    void setHeader(const QByteArray &name, const QByteArray &value);

    [[nodiscard]] static HttpResponse json(int status, const QByteArray &body);
    [[nodiscard]] static HttpResponse error(int status, const QString &code, const QString &message);
    [[nodiscard]] static HttpResponse bytes(int status, const QByteArray &body,
                                            const QByteArray &contentType);
    /// Serves `path` with `Range`, `If-None-Match` and HEAD support. 404 when
    /// the file cannot be opened.
    [[nodiscard]] static HttpResponse fromFile(const HttpRequest &request, const QString &path,
                                           const QByteArray &contentType,
                                           const QByteArray &cacheControl);
};

class HttpConnection;

/// The handle a handler answers through. A request may be answered later
/// (after a probe or an encoder start), and the connection may close first:
/// `respond` then does nothing, and `closed` callbacks run.
class HttpExchange final
{
public:
    explicit HttpExchange(HttpConnection *connection);

    void respond(HttpResponse response);
    [[nodiscard]] bool isOpen() const;
    /// Runs when the client goes away before or while the answer is sent.
    void onClosed(std::function<void()> callback);

private:
    friend class HttpConnection;
    QPointer<HttpConnection> m_connection;
    bool m_answered{false};
    std::function<void()> m_closed;
};

using HttpHandler = std::function<void(const HttpRequest &, std::shared_ptr<HttpExchange>)>;

/// A small HTTP/1.1 server: keep-alive, one request at a time per
/// connection, bounded headers and bodies, and file streaming paced by the
/// socket's drain so a slow phone holds no more than a few hundred kilobytes
/// of a film in memory. TLS is left to the tunnel or reverse proxy in front.
class HttpServer final : public QObject
{
    Q_OBJECT

public:
    explicit HttpServer(HttpHandler handler, QObject *parent = nullptr);
    ~HttpServer() override;

    bool listen(const QHostAddress &address, quint16 port);
    [[nodiscard]] quint16 port() const;
    [[nodiscard]] QString errorString() const;
    /// Closes the listener and every open connection.
    void close();

private:
    void acceptConnections();

    QTcpServer m_listener;
    HttpHandler m_handler;
};

class HttpConnection final : public QObject
{
    Q_OBJECT

public:
    HttpConnection(QTcpSocket *socket, const HttpHandler &handler, QObject *parent);
    ~HttpConnection() override;

    void send(HttpResponse response);
    void closeNow();

private:
    void readIncoming();
    bool parseHead(qsizetype headEnd);
    void dispatch();
    void pumpFile();
    void pumpStream();
    void finishResponse();
    void failAndClose(int status, const QString &message);
    void socketGone();

    QTcpSocket *m_socket;
    HttpHandler m_handler;
    QByteArray m_buffer;
    HttpRequest m_request;
    bool m_haveHead{false};
    qint64 m_bodyExpected{0};
    bool m_busy{false};
    bool m_keepAlive{true};
    std::weak_ptr<HttpExchange> m_exchange;

    // The file being streamed.
    std::shared_ptr<QIODevice> m_file;
    qint64 m_fileRemaining{0};
    // The entity being produced.
    std::shared_ptr<BodyStream> m_stream;
};

/// Constant-time comparison: the time taken depends on the lengths only.
[[nodiscard]] bool constantTimeEquals(const QByteArray &left, const QByteArray &right);

} // namespace server
