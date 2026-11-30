// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The BLTE container every object on a TACT CDN arrives in. Written from the
// public sources https://wowdev.wiki/BLTE and
// https://cascette-rs.readthedocs.io/en/latest/compression/blte.html, checked
// against the synthetic builds of tests/synthetic and the *.encoding and
// *.install objects of a recording of build 37.0.2.256589.255790-eu
// ($TAVERN_RECORDINGS, build/recordings by default; not in the repository).
//
// The profile this decoder implements is the one Hearthstone's data uses:
//
// - a header with chunk table format 0x0f (24-byte records), or the
//   documented headerless variant (header size 0, one chunk to the end);
// - chunk modes 'N' (stored) and 'Z' (one zlib stream).
//
// Every other table format and every other mode ('E' encrypted, 'F' nested
// BLTE, '4' LZ4, ...) is an Unsupported error that names it.
//
// What is checked, in this order, before anything is allocated for the
// output: the table's lengths against the object's real length, the
// object's encoding key (MD5 of the header, or of the whole object without a
// header), each chunk's MD5, its mode, and that the declared sizes are
// possible: a stored chunk is exactly one byte longer than its content, a
// zlib chunk cannot expand beyond zlib's maximum ratio, and the total stays
// under the caller's expectation and limit. Only then is the output buffer
// allocated, at the declared total, and each chunk decoded into it; a zlib
// stream that ends early, runs past its declared size, or leaves input
// unused is an error. Finally the content key, if the caller gave one, is
// compared with the MD5 of the output.

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QtGlobal>

#include <optional>

#include "md5.h"
#include "result.h"

namespace tavern {

// What the caller knows about the object before decoding it, usually from
// the build config or the encoding table.
struct BlteExpected {
    // The key the object was fetched by. Always checked.
    Md5 encodingKey{};
    // Checked when given.
    std::optional<Md5> contentKey;
    std::optional<quint64> encodedSize;
    std::optional<quint64> decodedSize;
};

struct BlteLimits {
    // The most output one object may declare. The largest file of the
    // reference install is 143 MB; the default leaves room for growth.
    qint64 maxDecodedSize = qint64(1) << 30;
};

struct BlteChunk {
    // The mode byte, 'N' or 'Z'.
    char mode = 0;
    quint32 encodedSize = 0;
    quint32 decodedSize = 0;
};

struct BlteObject {
    QByteArray content;
    // 0 for the headerless variant.
    quint32 headerSize = 0;
    QList<BlteChunk> chunks;
};

Result<BlteObject> decodeBlte(QByteArrayView object, const BlteExpected &expected, const BlteLimits &limits = {});

} // namespace tavern
