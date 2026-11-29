#pragma once

// What a download asks for, and the knobs of the Downloader that runs it.
// Uses: the config files and indexes of doc-2 (small, whole, to memory, MD5
// of the whole body known), the encoding and install manifests (a few MB,
// size known), and objects cut out of CDN archives of hundreds of MB with a
// byte range (doc-3, archive index step 3), written to memory or a file.

#include "md5.h"

#include <QString>
#include <QtGlobal>

#include <chrono>
#include <optional>

namespace tavern::net {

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
    // MD5 of the whole body (a config file's name, doc-2 fact 5).
    std::optional<Md5> expectedMd5;
    // Empty: the body is returned in memory. Otherwise the body is streamed
    // to this file, which appears only once the whole body arrived and
    // passed every check (QSaveFile), so a failed download never leaves a
    // partial file under the final name. The directory must exist.
    QString destination;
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
    // CDN archive of a few hundred MB (doc-3).
    qint64 maxBodyBytes = qint64(2) * 1024 * 1024 * 1024;
    // Cap on a body kept in memory; larger ones must go to a file.
    qint64 maxMemoryBytes = qint64(64) * 1024 * 1024;
    // Redirects followed per attempt (never from https to http).
    int maxRedirects = 3;
    // At most one progress signal per request per interval, plus one at the
    // end of the successful attempt.
    std::chrono::milliseconds progressInterval{100};
};

} // namespace tavern::net
