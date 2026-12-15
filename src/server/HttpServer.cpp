#include "server/HttpServer.hpp"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#include "support/Logging.hpp"

namespace server
{
namespace
{
constexpr qsizetype kMaxHeadBytes = 32 * 1024;
constexpr qint64 kMaxBodyBytes = 1024 * 1024;
constexpr qint64 kChunkBytes = 256 * 1024;
constexpr qint64 kHighWaterBytes = 1024 * 1024;
// A connection that sends nothing for this long is dropped, so a client that
// opens sockets and never finishes a request cannot pin them.
constexpr int kIdleTimeoutMs = 60'000;

[[nodiscard]] QByteArray reasonPhrase(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 413: return "Payload Too Large";
    case 416: return "Range Not Satisfiable";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Status";
    }
}

[[nodiscard]] QByteArray httpDate(const QDateTime &time)
{
    return QLocale::c()
        .toString(time.toUTC(), QStringLiteral("ddd, dd MMM yyyy hh:mm:ss 'GMT'"))
        .toLatin1();
}
} // namespace

bool constantTimeEquals(const QByteArray &left, const QByteArray &right)
{
    // Every byte of the longer input is visited, so neither the position of
    // the first difference nor the shorter length shortens the loop.
    const qsizetype length = std::max(left.size(), right.size());
    unsigned char difference = left.size() == right.size() ? 0 : 1;
    for (qsizetype index = 0; index < length; ++index) {
        const auto a = index < left.size() ? static_cast<unsigned char>(left.at(index)) : 0;
        const auto b = index < right.size() ? static_cast<unsigned char>(right.at(index)) : 0;
        difference |= static_cast<unsigned char>(a ^ b);
    }
    return difference == 0;
}

void HttpResponse::setHeader(const QByteArray &name, const QByteArray &value)
{
    for (auto &header : headers) {
        if (header.first.compare(name, Qt::CaseInsensitive) == 0) {
            header.second = value;
            return;
        }
    }
    headers.push_back({name, value});
}

HttpResponse HttpResponse::json(int status, const QByteArray &body)
{
    HttpResponse response;
    response.status = status;
    response.body = body;
    response.setHeader("Content-Type", "application/json; charset=utf-8");
    response.setHeader("Cache-Control", "no-store");
    return response;
}

HttpResponse HttpResponse::error(int status, const QString &code, const QString &message)
{
    const QJsonObject object{{QStringLiteral("error"), code},
                             {QStringLiteral("message"), message}};
    return json(status, QJsonDocument(object).toJson(QJsonDocument::Compact));
}

HttpResponse HttpResponse::bytes(int status, const QByteArray &body, const QByteArray &contentType)
{
    HttpResponse response;
    response.status = status;
    response.body = body;
    response.setHeader("Content-Type", contentType);
    return response;
}

HttpResponse HttpResponse::fromFile(const HttpRequest &request, const QString &path,
                                const QByteArray &contentType, const QByteArray &cacheControl)
{
    auto device = std::make_shared<QFile>(path);
    if (!device->open(QIODevice::ReadOnly)) {
        return error(404, QStringLiteral("not_found"), QStringLiteral("The file is not available."));
    }
    const QFileInfo info(*device);
    const qint64 size = device->size();
    const QByteArray etag = '"' + QByteArray::number(size, 16) + '-'
        + QByteArray::number(info.lastModified().toMSecsSinceEpoch(), 16) + '"';

    HttpResponse response;
    response.setHeader("Content-Type", contentType);
    response.setHeader("Accept-Ranges", "bytes");
    response.setHeader("ETag", etag);
    response.setHeader("Last-Modified", httpDate(info.lastModified()));
    if (!cacheControl.isEmpty()) {
        response.setHeader("Cache-Control", cacheControl);
    }
    response.headOnly = request.method == "HEAD";

    const QByteArray ifNoneMatch = request.header("if-none-match");
    if (!ifNoneMatch.isEmpty() && ifNoneMatch.contains(etag)) {
        response.status = 304;
        response.headOnly = true;
        return response;
    }

    qint64 start = 0;
    qint64 end = size - 1;
    bool partial = false;
    const QByteArray range = request.header("range").trimmed();
    // One range only; a list of ranges is answered with the whole file, which
    // RFC 9110 allows.
    if (range.startsWith("bytes=") && !range.contains(',')) {
        const QByteArray spec = range.mid(6).trimmed();
        const qsizetype dash = spec.indexOf('-');
        bool okStart = true;
        bool okEnd = true;
        if (dash < 0) {
            okStart = false;
        } else if (dash == 0) {
            // The last n bytes.
            const qint64 suffix = spec.mid(1).toLongLong(&okEnd);
            if (okEnd && suffix > 0) {
                start = std::max<qint64>(0, size - suffix);
                partial = true;
            } else {
                okStart = false;
            }
        } else {
            start = spec.left(dash).toLongLong(&okStart);
            const QByteArray last = spec.mid(dash + 1);
            if (!last.isEmpty()) {
                end = std::min(size - 1, last.toLongLong(&okEnd));
            }
            partial = okStart && okEnd;
        }
        if (!okStart || !okEnd || start >= size || start > end || start < 0) {
            HttpResponse unsatisfiable = error(416, QStringLiteral("range_not_satisfiable"),
                                               QStringLiteral("The range is outside the file."));
            unsatisfiable.setHeader("Content-Range", "bytes */" + QByteArray::number(size));
            return unsatisfiable;
        }
    }

    response.status = partial ? 206 : 200;
    if (partial) {
        response.setHeader("Content-Range", "bytes " + QByteArray::number(start) + '-'
                                                + QByteArray::number(end) + '/'
                                                + QByteArray::number(size));
    }
    response.file = device;
    response.offset = start;
    response.length = size == 0 ? 0 : end - start + 1;
    return response;
}

HttpExchange::HttpExchange(HttpConnection *connection)
    : m_connection(connection)
{
}

void HttpExchange::respond(HttpResponse response)
{
    if (m_answered) {
        return;
    }
    m_answered = true;
    if (m_connection) {
        m_connection->send(std::move(response));
    }
}

bool HttpExchange::isOpen() const
{
    return !m_answered && !m_connection.isNull();
}

void HttpExchange::onClosed(std::function<void()> callback)
{
    m_closed = std::move(callback);
}

HttpServer::HttpServer(HttpHandler handler, QObject *parent)
    : QObject(parent)
    , m_handler(std::move(handler))
{
    connect(&m_listener, &QTcpServer::newConnection, this, &HttpServer::acceptConnections);
}

HttpServer::~HttpServer()
{
    close();
}

bool HttpServer::listen(const QHostAddress &address, quint16 port)
{
    return m_listener.listen(address, port);
}

quint16 HttpServer::port() const
{
    return m_listener.serverPort();
}

QString HttpServer::errorString() const
{
    return m_listener.errorString();
}

void HttpServer::close()
{
    m_listener.close();
    const auto connections = findChildren<HttpConnection *>(Qt::FindDirectChildrenOnly);
    for (HttpConnection *connection : connections) {
        connection->closeNow();
    }
}

void HttpServer::acceptConnections()
{
    while (QTcpSocket *socket = m_listener.nextPendingConnection()) {
        new HttpConnection(socket, m_handler, this);
    }
}

HttpConnection::HttpConnection(QTcpSocket *socket, const HttpHandler &handler, QObject *parent)
    : QObject(parent)
    , m_socket(socket)
    , m_handler(handler)
{
    socket->setParent(this);
    auto *idle = new QTimer(this);
    idle->setSingleShot(true);
    idle->setInterval(kIdleTimeoutMs);
    idle->setObjectName(QStringLiteral("idle"));
    connect(idle, &QTimer::timeout, this, [this] {
        // A response still streaming is activity, not idleness.
        if (!m_busy) {
            closeNow();
        }
    });
    idle->start();
    connect(socket, &QTcpSocket::readyRead, this, [this, idle] {
        idle->start();
        readIncoming();
    });
    connect(socket, &QTcpSocket::bytesWritten, this, [this, idle] {
        idle->start();
        pumpFile();
        pumpStream();
    });
    connect(socket, &QTcpSocket::disconnected, this, &HttpConnection::socketGone);
    connect(socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (error != QAbstractSocket::RemoteHostClosedError) {
            socketGone();
        }
    });
}

HttpConnection::~HttpConnection()
{
    if (auto exchange = m_exchange.lock(); exchange && exchange->m_closed) {
        auto callback = std::move(exchange->m_closed);
        callback();
    }
}

void HttpConnection::socketGone()
{
    if (auto exchange = m_exchange.lock(); exchange && exchange->m_closed) {
        auto callback = std::move(exchange->m_closed);
        callback();
    }
    m_file.reset();
    if (m_stream) {
        m_stream->disconnect(this);
        m_stream.reset();
    }
    deleteLater();
}

void HttpConnection::closeNow()
{
    m_file.reset();
    if (m_stream) {
        m_stream->disconnect(this);
        m_stream.reset();
    }
    m_socket->abort();
    socketGone();
}

void HttpConnection::readIncoming()
{
    if (m_busy) {
        // One request at a time: the rest waits in the socket buffer until
        // the answer is out.
        return;
    }
    m_buffer.append(m_socket->readAll());
    if (!m_haveHead) {
        const qsizetype headEnd = m_buffer.indexOf("\r\n\r\n");
        if (headEnd < 0) {
            if (m_buffer.size() > kMaxHeadBytes) {
                failAndClose(400, QStringLiteral("The request head is too large."));
            }
            return;
        }
        if (headEnd > kMaxHeadBytes) {
            failAndClose(400, QStringLiteral("The request head is too large."));
            return;
        }
        if (!parseHead(headEnd)) {
            return;
        }
    }
    if (m_buffer.size() < m_bodyExpected) {
        return;
    }
    m_request.body = m_buffer.left(m_bodyExpected);
    m_buffer.remove(0, m_bodyExpected);
    dispatch();
}

bool HttpConnection::parseHead(qsizetype headEnd)
{
    const QByteArray head = m_buffer.left(headEnd);
    m_buffer.remove(0, headEnd + 4);
    const QList<QByteArray> lines = head.split('\n');
    const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
    if (requestLine.size() != 3 || !requestLine.at(2).startsWith("HTTP/1.")) {
        failAndClose(400, QStringLiteral("The request line is malformed."));
        return false;
    }
    m_request = HttpRequest{};
    m_request.method = requestLine.at(0);
    m_request.peer = m_socket->peerAddress();
    const QByteArray target = requestLine.at(1);
    const qsizetype question = target.indexOf('?');
    const QByteArray rawPath = question < 0 ? target : target.left(question);
    if (!rawPath.startsWith('/')) {
        failAndClose(400, QStringLiteral("The request target is malformed."));
        return false;
    }
    m_request.path = QUrl::fromPercentEncoding(rawPath);
    if (m_request.path.contains(QChar(0))) {
        failAndClose(400, QStringLiteral("The request target is malformed."));
        return false;
    }
    if (question >= 0) {
        m_request.query.setQuery(QString::fromUtf8(target.mid(question + 1)));
    }
    for (qsizetype index = 1; index < lines.size(); ++index) {
        const QByteArray line = lines.at(index).trimmed();
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0) {
            continue;
        }
        m_request.headers.insert(line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed());
    }
    const QByteArray connection = m_request.header("connection").toLower();
    m_keepAlive = requestLine.at(2) == "HTTP/1.1" ? !connection.contains("close")
                                                   : connection.contains("keep-alive");
    if (!m_request.header("transfer-encoding").isEmpty()) {
        failAndClose(501, QStringLiteral("Chunked request bodies are not accepted."));
        return false;
    }
    bool ok = true;
    const QByteArray length = m_request.header("content-length");
    m_bodyExpected = length.isEmpty() ? 0 : length.toLongLong(&ok);
    if (!ok || m_bodyExpected < 0) {
        failAndClose(400, QStringLiteral("The content length is malformed."));
        return false;
    }
    if (m_bodyExpected > kMaxBodyBytes) {
        failAndClose(413, QStringLiteral("The request body is too large."));
        return false;
    }
    m_haveHead = true;
    return true;
}

void HttpConnection::dispatch()
{
    m_haveHead = false;
    m_busy = true;
    auto exchange = std::make_shared<HttpExchange>(this);
    m_exchange = exchange;
    // The handler may answer at once or keep the exchange for later.
    m_handler(m_request, exchange);
}

void HttpConnection::send(HttpResponse response)
{
    if (m_socket->state() != QAbstractSocket::ConnectedState) {
        return;
    }
    QByteArray head = "HTTP/1.1 " + QByteArray::number(response.status) + ' '
        + reasonPhrase(response.status) + "\r\n";
    const qint64 entityLength = response.file ? response.length : response.body.size();
    bool hasLength = false;
    for (const auto &[name, value] : std::as_const(response.headers)) {
        if (name.compare("Content-Length", Qt::CaseInsensitive) == 0) {
            hasLength = true;
        }
        head += name + ": " + value + "\r\n";
    }
    if (response.stream) {
        head += "Transfer-Encoding: chunked\r\n";
    } else if (!hasLength && response.status != 304 && response.status != 204) {
        head += "Content-Length: " + QByteArray::number(entityLength) + "\r\n";
    }
    head += m_keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
    head += "\r\n";
    m_socket->write(head);

    const bool sendEntity = !response.headOnly && m_request.method != "HEAD";
    if (sendEntity && response.stream) {
        m_stream = std::move(response.stream);
        connect(m_stream.get(), &BodyStream::readyRead, this, &HttpConnection::pumpStream);
        // Queued: the producer may report its failure from inside a call
        // that this connection made.
        connect(m_stream.get(), &BodyStream::failed, this, &HttpConnection::closeNow,
                Qt::QueuedConnection);
        pumpStream();
        return;
    }
    if (sendEntity && response.file) {
        if (!response.file->seek(response.offset)) {
            closeNow();
            return;
        }
        m_file = response.file;
        m_fileRemaining = response.length;
        pumpFile();
        return;
    }
    if (sendEntity) {
        m_socket->write(response.body);
    }
    finishResponse();
}

void HttpConnection::pumpFile()
{
    if (!m_file) {
        return;
    }
    while (m_fileRemaining > 0 && m_socket->bytesToWrite() < kHighWaterBytes) {
        const QByteArray chunk = m_file->read(std::min(kChunkBytes, m_fileRemaining));
        if (chunk.isEmpty()) {
            // The file shrank under us; the promised length cannot be kept.
            closeNow();
            return;
        }
        m_fileRemaining -= chunk.size();
        m_socket->write(chunk);
    }
    if (m_fileRemaining <= 0) {
        m_file.reset();
        finishResponse();
    }
}

void HttpConnection::pumpStream()
{
    if (!m_stream) {
        return;
    }
    while (m_stream->bytesReady() > 0 && m_socket->bytesToWrite() < kHighWaterBytes) {
        const QByteArray chunk = m_stream->read(kChunkBytes);
        if (chunk.isEmpty()) {
            break;
        }
        m_socket->write(QByteArray::number(chunk.size(), 16) + "\r\n" + chunk + "\r\n");
    }
    if (m_stream->atEnd()) {
        m_stream->disconnect(this);
        m_stream.reset();
        m_socket->write("0\r\n\r\n");
        finishResponse();
    }
}

void HttpConnection::finishResponse()
{
    m_busy = false;
    m_exchange.reset();
    if (!m_keepAlive) {
        m_socket->disconnectFromHost();
        return;
    }
    // A pipelined request may already be waiting.
    if (m_socket->bytesAvailable() > 0 || !m_buffer.isEmpty()) {
        QTimer::singleShot(0, this, &HttpConnection::readIncoming);
    }
}

void HttpConnection::failAndClose(int status, const QString &message)
{
    m_keepAlive = false;
    m_busy = true;
    send(HttpResponse::error(status, QStringLiteral("bad_request"), message));
}

} // namespace server
