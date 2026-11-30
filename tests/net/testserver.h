// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A local HTTP/1.1 server for the download tests, on 127.0.0.1 only, that
// answers each path from a script: the right answer, or one of the ways a
// CDN host goes wrong (silence, a dropped connection, wrong lengths, an
// ignored Range header, error statuses, an endless body, a slow trickle,
// validators and If-Range as RFC 9110 13.1.5 has a server answer it, or a
// server that ignores If-Range).
// It runs in the test's own thread; the Downloader's network work runs in
// Qt's network thread, so the two never wait on each other.

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QTcpServer>
#include <QUrl>

#include <optional>

class QTcpSocket;

namespace tavern::test {

struct Script {
    int status = 200;
    QByteArray body{};
    // A request with "Range: bytes=a-b" to a 200 script gets 206 and that
    // slice of the body, as a correct server answers. False: the whole body
    // with 200, as a server that ignores Range does.
    bool honourRange = true;
    // The body is the slice of a larger object that starts at bodyOffset;
    // completeLength is that object's length (-1: bodyOffset + the body's
    // length). Lets a test serve a few recorded bytes of a 268 MB archive at
    // their real offset. A range outside the slice gets 416.
    qint64 bodyOffset = 0;
    qint64 completeLength = -1;
    // Sent as Content-Range instead of the correct one (and the status
    // becomes 206 if it was 200).
    std::optional<QByteArray> contentRange{};
    // -1: the true length of what the answer should carry; -2: no
    // Content-Length (the body ends when the connection closes); otherwise
    // this value, true or not.
    qint64 contentLength = -1;
    // Silence before the status line.
    int headerDelayMs = 0;
    // Body bytes actually sent before `then`; -1 sends all of it.
    qint64 sendBytes = -1;
    enum class Then { Close, Stall } then = Then::Close;
    // Ignore the body and keep sending bytes until the client goes away.
    bool endless = false;
    // Send the body `trickleBytes` at a time, one piece every
    // `trickleIntervalMs` (0: all at once).
    int trickleIntervalMs = 0;
    qint64 trickleBytes = 1;
    QList<QPair<QByteArray, QByteArray>> headers{};
    // Sent as ETag, Last-Modified and Date when not empty. A ranged request
    // with If-Range gets its range only when If-Range equals the ETag (a
    // strong one) or the Last-Modified, and the whole body with 200
    // otherwise; unless honourIfRange is false, a server that ignores the
    // header and slices whatever it has.
    QByteArray etag{};
    QByteArray lastModified{};
    QByteArray date{};
    bool honourIfRange = true;
    // With a trickle: the first burstBytes of the body go at once.
    qint64 burstBytes = 0;
};

struct Hit {
    QByteArray path;
    QByteArray range;
    QByteArray ifRange;
    // Milliseconds since the server started, when the request arrived.
    qint64 atMs = 0;
};

class TestServer : public QObject {
    Q_OBJECT

public:
    explicit TestServer(QObject *parent = nullptr);
    ~TestServer() override;

    bool listen();
    QUrl base() const;

    // The nth request to `path` gets sequence[n]; the last one repeats.
    void route(const QByteArray &path, QList<Script> sequence);
    void route(const QByteArray &path, Script script) { route(path, QList<Script>{std::move(script)}); }
    // The same for the requests to `path` whose Range header is exactly
    // `range` (empty: those without one), before the route for the path.
    // Qt sometimes sends a request again by itself on a new connection
    // when the server closes one early (measured: the same GET twice, 2 ms
    // apart); routes by Range keep such a copy from using up the answer
    // meant for the next step of a test.
    void route(const QByteArray &path, const QByteArray &range, QList<Script> sequence);

    QList<Hit> hits(const QByteArray &path) const;
    int hitCount(const QByteArray &path) const { return int(hits(path).size()); }
    // The most requests that were open at the same time.
    int maxConcurrent() const { return m_maxConcurrent; }
    int openConnections() const { return m_open; }
    // Body bytes handed to the sockets in all, for the endless scripts.
    qint64 bodyBytesWritten() const { return m_bodyBytes; }
    qint64 elapsedMs() const { return m_clock.elapsed(); }

private:
    struct Connection;
    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void respond(QTcpSocket *socket, const Script &script, const QByteArray &range, const QByteArray &ifRange);
    void writeBody(QTcpSocket *socket, QByteArray payload, const Script &script);
    void finish(QTcpSocket *socket, const Script &script);

    QTcpServer m_server;
    QElapsedTimer m_clock;
    QHash<QByteArray, QList<Script>> m_routes;
    QHash<QByteArray, int> m_served;
    QList<Hit> m_hits;
    QHash<QTcpSocket *, QByteArray> m_buffers;
    int m_open = 0;
    int m_maxConcurrent = 0;
    qint64 m_bodyBytes = 0;
};

} // namespace tavern::test
