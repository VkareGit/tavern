// SPDX-License-Identifier: GPL-3.0-or-later
#include "testserver.h"

#include <QHostAddress>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <memory>

namespace tavern::test {

namespace {

QByteArray reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 206: return "Partial Content";
    case 302: return "Found";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 416: return "Range Not Satisfiable";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "Status";
    }
}

// "bytes=a-b" with both ends given, which is all the Downloader sends.
std::optional<QPair<qint64, qint64>> parseRange(const QByteArray &header)
{
    if (!header.startsWith("bytes="))
        return std::nullopt;
    const QList<QByteArray> ends = header.mid(6).split('-');
    if (ends.size() != 2)
        return std::nullopt;
    bool firstOk = false, lastOk = false;
    const qint64 first = ends[0].toLongLong(&firstOk);
    const qint64 last = ends[1].toLongLong(&lastOk);
    if (!firstOk || !lastOk || first > last)
        return std::nullopt;
    return qMakePair(first, last);
}

} // namespace

TestServer::TestServer(QObject *parent) : QObject(parent)
{
    connect(&m_server, &QTcpServer::newConnection, this, &TestServer::onNewConnection);
}

TestServer::~TestServer()
{
    // The sockets are children of m_server and emit disconnected() while it
    // deletes them, after this object's other members are already gone.
    for (QTcpSocket *socket : m_server.findChildren<QTcpSocket *>())
        QObject::disconnect(socket, nullptr, this, nullptr);
}

bool TestServer::listen()
{
    m_clock.start();
    return m_server.listen(QHostAddress::LocalHost, 0);
}

QUrl TestServer::base() const
{
    return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()));
}

void TestServer::route(const QByteArray &path, QList<Script> sequence)
{
    m_routes.insert(path, std::move(sequence));
    m_served.insert(path, 0);
}

void TestServer::route(const QByteArray &path, const QByteArray &range, QList<Script> sequence)
{
    route(path + "\nrange=" + range, std::move(sequence));
}

QList<Hit> TestServer::hits(const QByteArray &path) const
{
    QList<Hit> matching;
    for (const Hit &hit : m_hits)
        if (hit.path == path)
            matching.append(hit);
    return matching;
}

void TestServer::onNewConnection()
{
    while (QTcpSocket *socket = m_server.nextPendingConnection()) {
        m_buffers.insert(socket, QByteArray());
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            if (socket->property("counted").toBool()) {
                socket->setProperty("counted", false);
                --m_open;
            }
            m_buffers.remove(socket);
            socket->deleteLater();
        });
    }
}

void TestServer::onReadyRead(QTcpSocket *socket)
{
    QByteArray &buffer = m_buffers[socket];
    buffer += socket->readAll();
    const qsizetype end = buffer.indexOf("\r\n\r\n");
    if (end < 0 || socket->property("answered").toBool())
        return;
    socket->setProperty("answered", true);
    const QList<QByteArray> lines = buffer.left(end).split('\n');
    const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
    Hit hit;
    hit.path = requestLine.value(1);
    hit.atMs = m_clock.elapsed();
    for (const QByteArray &line : lines.mid(1)) {
        const qsizetype colon = line.indexOf(':');
        if (colon > 0 && line.left(colon).trimmed().compare("range", Qt::CaseInsensitive) == 0)
            hit.range = line.mid(colon + 1).trimmed();
        if (colon > 0 && line.left(colon).trimmed().compare("if-range", Qt::CaseInsensitive) == 0)
            hit.ifRange = line.mid(colon + 1).trimmed();
    }
    m_hits.append(hit);
    socket->setProperty("counted", true);
    ++m_open;
    m_maxConcurrent = std::max(m_maxConcurrent, m_open);

    Script script;
    QByteArray key = hit.path + "\nrange=" + hit.range;
    if (!m_routes.contains(key))
        key = hit.path;
    const auto route = m_routes.constFind(key);
    if (route == m_routes.constEnd() || route->isEmpty()) {
        script.status = 404;
    } else {
        int &served = m_served[key];
        script = route->at(std::min<qsizetype>(served, route->size() - 1));
        ++served;
    }
    const QPointer<QTcpSocket> guard(socket);
    const QByteArray range = hit.range;
    const QByteArray ifRange = hit.ifRange;
    if (script.headerDelayMs > 0)
        QTimer::singleShot(script.headerDelayMs, this, [this, guard, script, range, ifRange] {
            if (guard)
                respond(guard, script, range, ifRange);
        });
    else
        respond(socket, script, range, ifRange);
}

void TestServer::respond(QTcpSocket *socket, const Script &script, const QByteArray &range, const QByteArray &ifRange)
{
    int status = script.status;
    QByteArray payload = script.body;
    QByteArray contentRange;
    const auto wanted = parseRange(range);
    // RFC 9110 13.1.5: the range only for the same representation.
    const bool sameObject = ifRange.isEmpty() || !script.honourIfRange
                            || (!script.etag.isEmpty() && !script.etag.startsWith("W/") && ifRange == script.etag)
                            || (!script.lastModified.isEmpty() && ifRange == script.lastModified);
    if (script.contentRange) {
        contentRange = *script.contentRange;
        if (status == 200)
            status = 206;
    } else if (wanted && script.honourRange && status == 200 && sameObject) {
        const qint64 sliceEnd = script.bodyOffset + script.body.size();
        const qint64 total = script.completeLength >= 0 ? script.completeLength : sliceEnd;
        const qint64 last = std::min(wanted->second, total - 1);
        if (wanted->first < script.bodyOffset || last >= sliceEnd || wanted->first > last) {
            status = 416;
            payload.clear();
            contentRange = "bytes */" + QByteArray::number(total);
        } else {
            status = 206;
            payload = script.body.mid(wanted->first - script.bodyOffset, last - wanted->first + 1);
            contentRange = "bytes " + QByteArray::number(wanted->first) + '-' + QByteArray::number(last) + '/'
                           + QByteArray::number(total);
        }
    }

    QByteArray head = "HTTP/1.1 " + QByteArray::number(status) + ' ' + reason(status) + "\r\n";
    if (script.contentLength == -1 && !script.endless)
        head += "Content-Length: " + QByteArray::number(payload.size()) + "\r\n";
    else if (script.contentLength >= 0)
        head += "Content-Length: " + QByteArray::number(script.contentLength) + "\r\n";
    if (!contentRange.isEmpty())
        head += "Content-Range: " + contentRange + "\r\n";
    if (!script.etag.isEmpty())
        head += "ETag: " + script.etag + "\r\n";
    if (!script.lastModified.isEmpty())
        head += "Last-Modified: " + script.lastModified + "\r\n";
    if (!script.date.isEmpty())
        head += "Date: " + script.date + "\r\n";
    for (const auto &[name, value] : script.headers)
        head += name + ": " + value + "\r\n";
    head += "Connection: close\r\n\r\n";
    socket->write(head);

    if (script.sendBytes >= 0)
        payload.truncate(script.sendBytes);
    writeBody(socket, std::move(payload), script);
}

void TestServer::writeBody(QTcpSocket *socket, QByteArray payload, const Script &script)
{
    if (script.endless) {
        // Keep a little in the socket's buffer and refill as it drains, so
        // the server sends as fast as the client reads and stops the moment
        // the client goes away.
        auto refill = std::make_shared<std::function<void()>>();
        const QPointer<QTcpSocket> guard(socket);
        *refill = [this, guard] {
            if (!guard || guard->state() != QAbstractSocket::ConnectedState)
                return;
            while (guard->bytesToWrite() < 256 * 1024) {
                const QByteArray chunk(64 * 1024, 'x');
                guard->write(chunk);
                m_bodyBytes += chunk.size();
            }
        };
        connect(socket, &QTcpSocket::bytesWritten, this, [refill] { (*refill)(); });
        (*refill)();
        return;
    }
    if (script.trickleIntervalMs > 0 && !payload.isEmpty()) {
        const QPointer<QTcpSocket> guard(socket);
        const qint64 burst = std::min<qint64>(script.burstBytes, payload.size());
        if (burst > 0) {
            socket->write(payload.left(burst));
            m_bodyBytes += burst;
            payload.remove(0, burst);
        }
        if (payload.isEmpty()) {
            finish(socket, script);
            return;
        }
        auto rest = std::make_shared<QByteArray>(std::move(payload));
        auto timer = new QTimer(socket);
        timer->setInterval(script.trickleIntervalMs);
        connect(timer, &QTimer::timeout, this, [this, guard, rest, timer, script] {
            if (!guard)
                return;
            const QByteArray piece = rest->left(script.trickleBytes);
            rest->remove(0, piece.size());
            guard->write(piece);
            m_bodyBytes += piece.size();
            if (rest->isEmpty()) {
                timer->stop();
                finish(guard, script);
            }
        });
        timer->start();
        return;
    }
    socket->write(payload);
    m_bodyBytes += payload.size();
    finish(socket, script);
}

void TestServer::finish(QTcpSocket *socket, const Script &script)
{
    // Stall: the connection stays open and silent until the client gives up.
    if (script.then == Script::Then::Close)
        socket->disconnectFromHost();
}

} // namespace tavern::test
