// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What one download request ends with. Every request handed to the
// Downloader ends exactly once, with one Outcome: either the body (or the
// file it was written to) or a NetError kind the installer branches on.
// The kinds are chosen by what the caller can do about them, not by which
// layer noticed the problem: a Stalled transfer is worth another try, a
// NotFound is worth another mirror but not the same one again, a Cancelled
// is the user's wish and ends everything.
//
// Written from: RFC 9110 sections 14 and 15
// (https://www.rfc-editor.org/rfc/rfc9110) for the status codes and byte
// ranges each kind stands for, RFC 6585 section 4 for 429, and the cdns
// table of https://wowdev.wiki/TACT#HTTP_URLs for what a failed host means
// (another host of the region serves the same files); the grouping into
// kinds is the project's own design.

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QtGlobal>

namespace tavern::net {

enum class NetError : quint8 {
    // The request succeeded.
    None,
    // The connection (name lookup, TCP connect, sending the request) did not
    // complete within the connect timeout.
    Timeout,
    // After the request was sent, no byte (header or body) arrived for the
    // stall timeout.
    Stalled,
    // The body arrived, but slower than the speed floor over a whole window
    // (Settings::minLineSpeed): a server that trickles just enough to keep
    // the stall timer from firing.
    TooSlow,
    // The connection failed or broke: refused, reset, closed early, garbage
    // instead of HTTP.
    Network,
    // 5xx, 408 or 429: the server says "not now".
    ServerError,
    // 404 or 410: the object is not on this host.
    NotFound,
    // Any other status that is not the one asked for (403, 400, a redirect
    // loop, ...).
    HttpError,
    // A byte range was asked for and the answer is not exactly that range:
    // 416, a 200 with the whole object, a Content-Range that differs.
    RangeNotSatisfied,
    // The body is shorter or longer than it has to be (the range asked for,
    // the size the caller expects, or the server's own Content-Length).
    LengthMismatch,
    // The body's MD5 is not the one the caller expects.
    Mismatch,
    // The body is (or says it will be) larger than the request's cap.
    TooLarge,
    // The response breaks HTTP in a way that is not a transport failure: an
    // unparsable Content-Length, a compressed body, 206 to a plain request.
    BadResponse,
    // The caller cancelled the request.
    Cancelled,
    // The destination file could not be opened, written or committed.
    FileError,
    // The request itself is unusable (no mirror, empty path, a range that
    // overflows, a body too large for memory); nothing was sent.
    InvalidRequest,
};

// What the Downloader does after an attempt fails with a kind.
enum class Disposition : quint8 {
    // Wait (growing pause) and try again, on the best mirror; the same
    // mirror may be used again if it is the only one left.
    Retry,
    // Try the next mirror at once; this mirror is not asked again for this
    // request. Does not use up a retry.
    NextHost,
    // End the request with this failure.
    Stop,
};

Disposition dispositionOf(NetError kind);

// Whether a failure of this kind says something about the host as a whole
// (it is down, slow, or serves broken answers), so later requests should
// prefer other mirrors. A 404 only says this host lacks one object.
bool demotesHost(NetError kind);

// A short stable name ("timeout", "stalled", ...), for logs and --json.
QString nameOf(NetError kind);

struct Outcome {
    NetError error = NetError::None;
    // Why it failed, for a human: which host, which status, how many bytes.
    QString message;
    // The URL of the last attempt: the one that answered on success.
    QUrl url;
    // The HTTP status of the last attempt that got one, 0 if none.
    int httpStatus = 0;
    // The body, when the request was for memory. Empty for a file request.
    QByteArray body;
    // Bytes received in the successful attempt (the body's length, or what
    // was written to the file).
    qint64 size = 0;
    // How many attempts were made, the successful one included.
    int attempts = 0;
    // One line per failed attempt, oldest first, for the log.
    QStringList history;

    bool ok() const noexcept { return error == NetError::None; }
};

} // namespace tavern::net

Q_DECLARE_METATYPE(tavern::net::Outcome)
