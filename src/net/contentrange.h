// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Strict parsers for the response headers a byte-range download depends on:
// the lengths, and the validators that say a resumed range is still the
// same object. They take the raw header bytes from the server, so anything
// that is not exactly the expected form is refused instead of being read
// loosely (a sign, spaces inside a number, a value that overflows qint64, a
// weak or unquoted entity tag, a date in an obsolete format).
// Source: RFC 9110, sections 8.6 (Content-Length), 14.4 (Content-Range),
// 8.8.3 (ETag), 5.6.7 (IMF-fixdate, the HTTP-date every sender must use)
// and 8.8.2.2 / 13.1.5 (when a Last-Modified may go into If-Range).

#include <QByteArrayView>
#include <QtGlobal>

#include <optional>

namespace tavern::net {

// "Content-Range: bytes first-last/complete" or "bytes first-last/*".
struct ContentRange {
    qint64 first = 0;
    qint64 last = 0;
    // The whole object's length, or -1 for "*".
    qint64 complete = -1;
};

// One or more decimal digits, nothing else, fitting in qint64.
std::optional<qint64> parseContentLength(QByteArrayView text);

// A satisfied byte range as above, with first <= last and, when the complete
// length is known, last < complete. The unsatisfied form "bytes */n" (sent
// with 416) is refused: it describes no bytes.
std::optional<ContentRange> parseContentRange(QByteArrayView text);

// A strong entity tag: DQUOTE *etagc DQUOTE, etagc being %x21, %x23-7E or
// obs-text (%x80-FF). A weak one ("W/" first) is refused: RFC 9110 13.1.5
// forbids it in If-Range.
bool isStrongEntityTag(QByteArrayView text);

// An IMF-fixdate ("Sun, 06 Nov 1994 08:49:37 GMT"), as seconds since
// 1970-01-01 00:00:00 UTC. The weekday must be the date's; the obsolete
// RFC 850 and asctime forms are refused.
std::optional<qint64> parseHttpDate(QByteArrayView text);

// Whether a Last-Modified may stand as a strong validator in If-Range: both
// it and the same response's Date parse, and it is at least 60 seconds
// older (RFC 9110 8.8.2.2).
bool isStrongLastModified(QByteArrayView lastModified, QByteArrayView date);

} // namespace tavern::net
