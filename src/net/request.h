// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What a download asks for, and the knobs of the Downloader that runs it.
// Uses: the config files and indexes of TACT (small, whole, to memory, MD5
// of the whole body known), the encoding and install manifests (a few MB,
// size known), and objects cut out of CDN archives of hundreds of MB with a
// byte range (the archive index gives offset and size), written to memory or
// a file.
//
// Written from https://wowdev.wiki/TACT (a config's name is the MD5 of its
// bytes; the archive index), with byte ranges as RFC 9110 section 14 defines
// them (https://www.rfc-editor.org/rfc/rfc9110#name-range-requests); the
// knobs (timeouts, retries, limits) are the project's own design, the
// speed floor and resuming are explained at their
// settings below.

#include "md5.h"
#include "netresult.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QUrl>
#include <QtGlobal>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace tavern::net {

// Takes a body as it arrives, instead of memory or a file: the installer
// decodes and proves each object while it streams, so no object
// is ever held whole in memory or written twice. Each function returns
// NetError::None or the kind the attempt fails with: Mismatch for bytes
// that are wrong (the attempt is retried and the host demoted, like a
// corrupt body), FileError for a local failure (the request stops). The
// sink is called from the Downloader's thread only.
//
// The calls of one request: begin(), write()..., then end() or abort(). When
// a connection breaks after enough of the body (Settings::resumeMinBytes),
// the Downloader neither aborts nor begins again: it calls resume() before
// the next attempt, and writes go on from that byte. A sink that cannot
// continue says so, and gets abort() and begin() as before.
class BodySink {
public:
    virtual ~BodySink();
    // A new attempt starts from the first byte; whatever an earlier attempt
    // wrote is void.
    virtual NetError begin(QString &message) = 0;
    // The next bytes of the body, never past the request's limits.
    virtual NetError write(QByteArrayView bytes, QString &message) = 0;
    // The whole body arrived and passed the Downloader's own checks
    // (length, range, MD5).
    virtual NetError end(QString &message) = 0;
    // The body is abandoned: failed, cancelled, or the Downloader is being
    // deleted. Not called after a successful end(), nor between a broken
    // attempt and the resume() of the next one.
    virtual void abort() = 0;
    // The next attempt continues the body at `offset`: everything written
    // since begin() is kept, and the next write() is byte `offset` of the
    // body. True when the sink can continue there; false (the default) and
    // the Downloader calls abort() and begin() and asks for the body from
    // its start. A sink that says true must prove the whole body itself (an
    // MD5, a key) before its end() succeeds: the Downloader then resumes even
    // where the server gave no validator for If-Range, and only that proof
    // tells a changed object glued to the old bytes from the real one.
    virtual bool resume(qint64 offset);
};

// Bytes [offset, offset + length) of the object; length > 0. Sent as
// "Range: bytes=offset-(offset+length-1)".
struct ByteRange {
    qint64 offset = 0;
    qint64 length = 0;
};

struct Request {
    // Appended to each mirror's base URL: "tpr/hs/config/db/9b/db9b...".
    // Leading slashes are ignored.
    QString path;
    // Ask for a part of the object; the answer must be exactly that part.
    std::optional<ByteRange> range;
    // For a whole object: the exact body length. Any other length is a
    // LengthMismatch, a longer body is cut off as soon as it overruns.
    std::optional<qint64> expectedSize;
    // MD5 of the whole body (a config file's name).
    std::optional<Md5> expectedMd5;
    // Empty: the body is returned in memory. Otherwise the body is streamed
    // to this file, which appears only once the whole body arrived and
    // passed every check (QSaveFile), so a failed download never leaves a
    // partial file under the final name. The directory must exist.
    QString destination;
    // Or the body goes to this sink (not together with a destination).
    // Like a file request, it is not bound by maxMemoryBytes.
    std::shared_ptr<BodySink> sink;
    // The most bytes this request may receive; 0 means the Downloader's
    // maxBodyBytes. A memory request is further capped by maxMemoryBytes.
    qint64 maxBytes = 0;
};

struct Settings {
    // Requests in flight at the same time. Each one gets its own connection
    // pool, so no request waits inside Qt for a connection while its connect
    // timer runs.
    int parallel = 4;
    // Name lookup + TCP connect + sending the request.
    std::chrono::milliseconds connectTimeout{10'000};
    // No byte of response for this long, after the request was sent. Until
    // the headers are complete only their completion counts as data, so
    // the whole header block must arrive within this time.
    std::chrono::milliseconds stallTimeout{20'000};
    // Further tries after the first one, for failures worth retrying
    // (dispositionOf() == Retry). Trying another mirror after a NotFound
    // does not count.
    int retries = 3;
    // Pause before retry n (n = 1, 2, ...): retryDelay * 2^(n-1), at most
    // maxRetryDelay, shortened by up to retryJitter of itself at random so
    // many clients that failed together do not retry together. A jitter
    // below 0.5 keeps every pause longer than the one before it.
    std::chrono::milliseconds retryDelay{1'000};
    std::chrono::milliseconds maxRetryDelay{30'000};
    double retryJitter = 0.2;
    // Cap on any one body. The largest object Tavern fetches whole is a
    // CDN archive of a few hundred MB.
    qint64 maxBodyBytes = qint64(2) * 1024 * 1024 * 1024;
    // Cap on a body kept in memory; larger ones must go to a file.
    qint64 maxMemoryBytes = qint64(64) * 1024 * 1024;
    // Redirects followed per attempt (never from https to http).
    int maxRedirects = 3;
    // When set, every address a redirect leads to is shown to it first, and
    // the redirect is followed only when it says true; otherwise the attempt
    // fails as HttpError without a connection to that address (Tavern's
    // own update asks only the hosts it measured, src/selfupdate).
    std::function<bool(const QUrl &)> redirectAllowed;
    // The speed floor. The stall timer alone lets a server that
    // sends one byte just before each stallTimeout hold a request for
    // cap * stallTimeout. So the body of every attempt must also keep an
    // average: over every minSpeedWindow (a sliding window, judged once a
    // tick), at least minLineSpeed / max(parallel, 8) bytes per second, or
    // what was still missing of the body at the start of the window,
    // whichever is less. Below it the attempt fails as TooSlow: retried,
    // its mirror demoted (another one is asked next), and past
    // resumeMinBytes it continues where it was.
    //
    // Why these numbers. The slowest line that must work is a 30-50 kB/s
    // mobile link; minLineSpeed is about a quarter of 30 kB/s, so a line at
    // that speed keeps four times the floor in hand for unequal shares
    // between connections, other traffic of the machine and short dead
    // spots. The floor is divided among the requests that may run at once,
    // and never among fewer than eight: a request that runs alone still
    // shares the line with whatever else the machine sends. So
    // one request needs 1 000 B/s at up to 8 in parallel (the command
    // line's default), 250 B/s at 32 (its maximum), against a fair share of
    // 3 750 and 940 B/s on a 30 kB/s line. The window is longer than the
    // stall timeout, so a silence the stall timer tolerates (up to 20 s)
    // does not trip the floor alone, and as long as Cargo's own low-speed
    // window (http.low-speed-limit over http.timeout, 30 s:
    // https://doc.rust-lang.org/cargo/reference/config.html#httplow-speed-limit;
    // curl's CURLOPT_LOW_SPEED_LIMIT and _TIME are the same idea,
    // https://curl.se/libcurl/c/CURLOPT_LOW_SPEED_LIMIT.html). Measured on
    // Blizzard's CDN (2026-11-30, from home): one request of 2.1 MB at
    // 31 MB/s (tests/fetchbench real, no attempt retried), and an install
    // of the 127 managed DLLs (16.7 MB in 8 requests) at 15 MB/s together,
    // about 2 MB/s a request: two thousand times this floor.
    //
    // What does not trip it: a short body finishes before a whole window
    // has passed, and nothing is judged before that, however slow its
    // average; the time before the headers is the stall timer's, not the
    // floor's; a body whose last byte has arrived is never cut while its
    // end is processed (the "what was still missing" above); a body that
    // slows down at its end is judged by whole windows, so its faster part
    // still counts for the window after it; and a pause of the Downloader's
    // own thread (a slow disk, a long callback) restarts every window
    // instead of counting against the servers. 0 turns it off.
    qint64 minLineSpeed = 8'000;
    std::chrono::milliseconds minSpeedWindow{30'000};
    // Resuming. When a connection breaks (a reset, a stall, the
    // speed floor, a body that ends early) after at least this many bytes
    // of the body arrived, the next attempt asks only for the rest: a Range
    // from the next byte (of the object, or of the archive range the
    // request already was), with If-Range carrying the validator the server
    // gave (its strong ETag, asked of the same host; otherwise a
    // Last-Modified older than the answer's Date by 60 s, RFC 9110 sections
    // 8.8.2.2 and 13.1.5). Without a validator it resumes only for a body
    // that is proven whole anyway (an expected MD5, or a sink that says it
    // proves; see BodySink::resume). An answer that is not exactly the rest
    // of the same object (200 to a resumed whole object, a wrong
    // Content-Range or length, 416, another ETag or Last-Modified) starts
    // the body again from its first byte, never glues. Both CDN hosts honour
    // If-Range (measured 2026-11-30: level3.blizzard.com sends an ETag,
    // eu.cdn.blizzard.com only Last-Modified; a wrong validator gets 200 and
    // the whole object from both). Below this size a restart costs at most
    // about two seconds on a 30 kB/s line, so it is not worth a validator.
    // 0 turns resuming off.
    qint64 resumeMinBytes = 64 * 1024;
    // At most one progress signal per request per interval, plus one at the
    // end of the successful attempt.
    std::chrono::milliseconds progressInterval{100};
    // Sent as User-Agent.
    QByteArray userAgent = "Tavern";
};

} // namespace tavern::net
