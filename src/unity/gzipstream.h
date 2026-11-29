// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A streaming gzip decoder: compressed bytes go in piece by piece, the
// decompressed bytes come out piece by piece, and no more than one input
// piece and one 256 KiB output buffer are held at a time. Written from
// behaviour card doc-5 ("Karta: odtwarzacz Unity"), fact F3 (the Payload of
// the Unity package is gzip, "1f 8b 08"); public source: RFC 1952,
// https://www.rfc-editor.org/rfc/rfc1952.html (member header, flags,
// trailer). The deflate data itself is inflated by zlib in raw mode; the
// header and the trailer are read here, through ByteReader, so every limit
// is ours:
//
//   - header: ID1 0x1f, ID2 0x8b, CM 8, no reserved flag bits; the optional
//     FEXTRA, FNAME and FCOMMENT fields are bounded and skipped, an FHCRC is
//     checked;
//   - trailer: the CRC-32 and the length (mod 2^32) of the output must match;
//   - exactly one member: a byte after the trailer is an error. The Unity
//     payload is one member that ends exactly at the end of the Payload
//     (measured), and a variant nobody needs is better refused than half
//     supported;
//   - the output is capped (maxOutput), checked as it grows, so a small
//     input that inflates to gigabytes stops at the cap.
//
// After the first error every later call returns the same error.

#include <QByteArray>
#include <QByteArrayView>
#include <QtGlobal>

#include <functional>
#include <memory>
#include <optional>

#include "result.h"

namespace tavern::unity {

struct GzipLimits {
    // The real payload inflates to 219 191 296 bytes.
    quint64 maxOutput = quint64(1) << 30;
    // FEXTRA can be 65 535 bytes; the file name and comment are capped
    // below, so a header longer than this is not one.
    qsizetype maxHeaderBytes = 70 * 1024;
    qsizetype maxNameBytes = 1024;
};

// Receives decompressed bytes; an error stops the decoder.
using ByteSink = std::function<Status(QByteArrayView)>;

// The length of the gzip member header at the start of `bytes`, nullopt if
// more bytes are needed to tell, or an error.
Result<std::optional<qsizetype>> parseGzipHeader(QByteArrayView bytes, const GzipLimits &limits = {});

class GzipDecoder {
public:
    explicit GzipDecoder(GzipLimits limits = {});
    ~GzipDecoder();
    GzipDecoder(const GzipDecoder &) = delete;
    GzipDecoder &operator=(const GzipDecoder &) = delete;

    // Decodes `input`; every decompressed piece is handed to `sink` before
    // feed returns.
    Status feed(QByteArrayView input, const ByteSink &sink);
    // All input was given: the member must be complete, trailer included.
    Status finish();

    bool done() const;
    quint64 outputSize() const;

private:
    struct State;
    std::unique_ptr<State> m;
};

} // namespace tavern::unity
