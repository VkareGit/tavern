// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Strict parsers for the two response headers a byte-range download depends
// on. They take the raw header bytes from the server, so anything that is
// not exactly the expected form is refused instead of being read loosely
// (a sign, spaces inside a number, a value that overflows qint64).
// Source: RFC 9110, sections 8.6 (Content-Length) and 14.4 (Content-Range).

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

} // namespace tavern::net
