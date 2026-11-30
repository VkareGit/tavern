// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the streaming gzip decoder (src/unity/gzipstream.h)
// that unpacks the Payload of Unity's player package as it downloads.
//
// The decoder reads the gzip header and trailer itself and hands only the
// deflate data to zlib, so it is compared with zlib reading the whole
// member on its own (inflate with gzip framing, RFC 1952):
//
//  - whatever the decoder accepts, zlib accepts too, with the same bytes,
//    and nothing follows the member;
//  - whatever zlib accepts as exactly one member with nothing after it,
//    the decoder accepts too, as long as the header's optional fields are
//    within the decoder's documented limits (inputs here are at most 4 KiB
//    and the name limit is raised to 8 KiB, which keeps them inside);
//  - the result does not depend on how the input is cut into pieces: the
//    input picks a piece size, and the decoder fed in those pieces agrees
//    with the decoder fed everything at once;
//  - the output never passes the cap, and the decoder's count of output
//    bytes is the number of bytes it handed out.
//
// The input's first byte is the piece size; the rest is the gzip data.
// Seeds: the head of a cpio payload generated in the real one's shape
// (tests/unity/testpackages.h, written by tests/unity/samples), and of
// Unity's recorded one when it is present (not part of the repository),
// gzipped plainly, with a name, and with every optional header field
// (tools/make_fuzz_seeds.py gzip).

#include <QByteArray>

#include <zlib.h>

#include <cstdint>
#include <optional>

#include "../check.h"
#include "gzipstream.h"

using namespace tavern;

namespace {

constexpr quint64 outputCap = 1 << 20;

struct Decoded {
    bool ok = false;
    QByteArray output;
};

Decoded ours(QByteArrayView input, qsizetype piece)
{
    unity::GzipLimits limits;
    limits.maxOutput = outputCap;
    limits.maxNameBytes = 8192;
    unity::GzipDecoder decoder(limits);
    Decoded result;
    const unity::ByteSink sink = [&result](QByteArrayView bytes) -> Status {
        result.output += bytes;
        FUZZ_CHECK(quint64(result.output.size()) <= outputCap);
        return {};
    };
    for (qsizetype at = 0; at < input.size(); at += piece) {
        if (!decoder.feed(input.sliced(at, std::min(piece, input.size() - at)), sink))
            return result;
    }
    result.ok = decoder.finish().ok();
    FUZZ_CHECK(decoder.outputSize() == quint64(result.output.size()));
    FUZZ_CHECK(!result.ok || decoder.done());
    return result;
}

// zlib alone: true when the input is exactly one complete gzip member.
std::optional<QByteArray> zlibAlone(QByteArrayView input)
{
    z_stream stream{};
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK)
        __builtin_trap();
    QByteArray output;
    char buffer[16384];
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.data()));
    stream.avail_in = uInt(input.size());
    int status = Z_OK;
    while (status == Z_OK) {
        stream.next_out = reinterpret_cast<Bytef *>(buffer);
        stream.avail_out = sizeof buffer;
        status = inflate(&stream, Z_NO_FLUSH);
        output.append(buffer, qsizetype(sizeof buffer - stream.avail_out));
        if (quint64(output.size()) > outputCap) {
            status = Z_BUF_ERROR;
            break;
        }
        if (status == Z_BUF_ERROR && stream.avail_in == 0)
            break;
    }
    const bool complete = status == Z_STREAM_END && stream.avail_in == 0;
    inflateEnd(&stream);
    if (!complete)
        return std::nullopt;
    return output;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    if (size < 1 || size > 4097)
        return 0;
    const qsizetype piece = 1 + data[0];
    const QByteArrayView input(reinterpret_cast<const char *>(data + 1), qsizetype(size - 1));
    const Decoded whole = ours(input, qMax<qsizetype>(1, input.size()));
    const Decoded pieces = ours(input, piece);
    FUZZ_CHECK(whole.ok == pieces.ok);
    if (whole.ok)
        FUZZ_CHECK(whole.output == pieces.output);

    const auto reference = zlibAlone(input);
    if (whole.ok) {
        if (!reference)
            std::fprintf(stderr, "fuzz_gzip: the decoder accepted what zlib refuses\n");
        FUZZ_CHECK(reference.has_value());
        FUZZ_CHECK(*reference == whole.output);
    } else if (reference) {
        std::fprintf(stderr, "fuzz_gzip: zlib accepted what the decoder refuses\n");
        FUZZ_CHECK(false);
    }
    [[maybe_unused]] const auto header = unity::parseGzipHeader(input);
    return 0;
}
