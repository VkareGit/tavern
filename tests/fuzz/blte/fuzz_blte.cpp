// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the BLTE decoder (src/engine/blte.h).
//
// An input that starts with "BLTE" is treated as an object off the wire and
// decoded twice:
//
// 1. as it is, with the encoding key taken from its own header, so the
//    decoder reaches the chunk table and the chunk checksums;
// 2. reframed: the chunks that lie wholly inside the input get a fresh
//    header with their real MD5s (and the key to match), so mutated chunk
//    bytes, modes and size fields get past the checksums into the mode
//    checks and zlib, which random bytes could never do against an MD5.
//
// Any other input is a script: the harness builds an object from chunks it
// chooses (stored, zlib, unsupported modes; honest or lying sizes; zlib
// streams cut, extended or bit-flipped), decodes it and compares the result
// with what it knows the answer must be: the exact content for an honest
// object, and an error for every lie it told. A wrong answer traps like a
// crash does.
//
// Every decode is run a second time through the streaming decoder
// (bltestream.h), fed in pieces whose size the input picks, and the two must
// agree: both accept with the same content, or both refuse.
//
// The seeds are the BLTE objects of the synthetic builds and of any
// recording: the two manifests and the recorded archive members and loose
// object (tools/make_fuzz_seeds.py blte; bin/fuzz writes them).
// Run by bin/check; by hand:
//   build/check/fuzz/tests/fuzz/blte/fuzz_blte -max_total_time=60 build/fuzz-corpus/blte build/check/fuzz-seeds/blte

#include <fuzzer/FuzzedDataProvider.h>

#include <QByteArray>
#include <QHash>

#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <vector>

#include "blte.h"
#include "bltestream.h"
#include "md5.h"

using namespace tavern;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_blte: check failed at line %d: %s\n", __LINE__, #condition);              \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

// Small enough that a hostile header cannot make the harness hit
// libFuzzer's memory limit, large enough for both recorded objects.
BlteLimits fuzzLimits()
{
    BlteLimits limits;
    limits.maxDecodedSize = 64 << 20;
    return limits;
}

quint32 readU32(const QByteArray &data, qsizetype at)
{
    quint32 value = 0;
    for (qsizetype i = 0; i < 4; ++i)
        value = (value << 8) | static_cast<quint8>(data.at(at + i));
    return value;
}

// The key the object claims for itself: MD5 of the header, or of the whole
// object when the header size is 0 or does not fit.
Md5 ownKey(const QByteArray &object)
{
    if (object.size() < 8)
        return md5Of(object);
    const quint32 header = readU32(object, 4);
    if (header == 0 || header > quint32(object.size()))
        return md5Of(object);
    return md5Of(QByteArrayView(object).first(header));
}

// Invariants every successful decode must keep, whatever the input was.
void checkDecoded(const Result<BlteObject> &decoded, qsizetype objectSize)
{
    if (!decoded)
        return;
    CHECK(!decoded->chunks.isEmpty());
    quint64 total = 0;
    quint64 encoded = 0;
    for (const BlteChunk &chunk : decoded->chunks) {
        CHECK(chunk.mode == 'N' || chunk.mode == 'Z');
        CHECK(chunk.mode != 'N' || chunk.decodedSize + 1 == chunk.encodedSize || decoded->headerSize == 0);
        total += chunk.decodedSize;
        encoded += chunk.encodedSize;
    }
    CHECK(total == quint64(decoded->content.size()));
    if (decoded->headerSize > 0) {
        CHECK(decoded->headerSize == 12 + 24 * quint32(decoded->chunks.size()));
        CHECK(decoded->headerSize + encoded == quint64(objectSize));
    } else {
        CHECK(decoded->chunks.size() == 1);
        CHECK(8 + encoded == quint64(objectSize));
    }
}

// The streaming decoder must reach the same verdict as decodeBlte on the
// same object and expectations, wherever the pieces are cut.
void checkStreamedAgrees(const QByteArray &object, const BlteExpected &expected, const Result<BlteObject> &whole)
{
    const qsizetype step = 1 + qsizetype(qHash(object) % 4099);
    MemorySink sink;
    const auto streamed = decodeBlteStreamed(object, expected, sink, fuzzLimits(), step);
    if (streamed.ok() != whole.ok())
        std::fprintf(stderr, "fuzz_blte: in memory %s, streamed %s\n", whole ? "ok" : qPrintable(whole.error().message),
                     streamed ? "ok" : qPrintable(streamed.error().message));
    CHECK(streamed.ok() == whole.ok());
    if (whole) {
        CHECK(sink.content == whole->content);
        CHECK(streamed->contentSize == quint64(whole->content.size()));
        CHECK(streamed->chunks.size() == whole->chunks.size());
        CHECK(streamed->headerSize == whole->headerSize);
        CHECK(streamed->contentKey == md5Of(whole->content));
    }
}

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

void rawObject(const QByteArray &object)
{
    const BlteLimits limits = fuzzLimits();
    const BlteExpected own{ownKey(object), {}, {}, {}};
    const auto decoded = decodeBlte(object, own, limits);
    checkDecoded(decoded, object.size());
    checkStreamedAgrees(object, own, decoded);

    // Reframe: keep the chunks that lie wholly inside the buffer, as the
    // table places them, and write a fresh header around them with the
    // original table format byte, the original size fields and the chunks'
    // real checksums. libFuzzer caps inputs at 1 MB, so this is also what
    // lets the first chunks of the 3 MB recorded seeds reach zlib.
    if (object.size() < 12)
        return;
    const quint32 header = readU32(object, 4);
    const quint64 count = (quint64(static_cast<quint8>(object.at(9))) << 16)
                          | (quint64(static_cast<quint8>(object.at(10))) << 8) | quint64(static_cast<quint8>(object.at(11)));
    QByteArray table;
    QByteArray body;
    quint32 kept = 0;
    quint64 chunkStart = header;
    for (quint64 i = 0; i < count; ++i) {
        const quint64 record = 12 + 24 * i;
        if (record + 24 > quint64(object.size()))
            break;
        const quint32 size = readU32(object, qsizetype(record));
        if (chunkStart > quint64(object.size()) || size > quint64(object.size()) - chunkStart)
            break;
        const QByteArrayView chunk = QByteArrayView(object).sliced(qsizetype(chunkStart), qsizetype(size));
        appendU32(table, size);
        appendU32(table, readU32(object, qsizetype(record + 4)));
        const Md5 checksum = md5Of(chunk);
        table.append(reinterpret_cast<const char *>(checksum.data()), qsizetype(checksum.size()));
        body += chunk;
        chunkStart += size;
        ++kept;
    }
    if (kept == 0)
        return;
    QByteArray framed("BLTE");
    appendU32(framed, 12 + 24 * kept);
    framed.append(object.at(8));
    framed.append(static_cast<char>((kept >> 16) & 0xff));
    framed.append(static_cast<char>((kept >> 8) & 0xff));
    framed.append(static_cast<char>(kept & 0xff));
    const Md5 key = md5Of(framed + table);
    framed += table + body;
    const auto reframed = decodeBlte(framed, BlteExpected{key, {}, {}, {}}, limits);
    checkDecoded(reframed, framed.size());
    checkStreamedAgrees(framed, BlteExpected{key, {}, {}, {}}, reframed);
}

QByteArray deflate(const std::vector<char> &content, int level)
{
    uLongf bound = compressBound(uLong(content.size()));
    QByteArray out(qsizetype(bound), Qt::Uninitialized);
    if (compress2(reinterpret_cast<Bytef *>(out.data()), &bound, reinterpret_cast<const Bytef *>(content.data()),
                  uLong(content.size()), level)
        != Z_OK)
        __builtin_trap();
    out.resize(qsizetype(bound));
    return out;
}

void scriptedObject(FuzzedDataProvider &input)
{
    const int count = input.ConsumeIntegralInRange<int>(1, 8);
    QByteArray table;
    QByteArray body;
    QByteArray content;
    bool honest = true;
    bool unsupported = false;
    for (int i = 0; i < count; ++i) {
        const std::vector<char> data = input.ConsumeBytes<char>(input.ConsumeIntegralInRange<std::size_t>(0, 4096));
        QByteArray chunk;
        quint32 declared = quint32(data.size());
        switch (input.ConsumeIntegralInRange<int>(0, 3)) {
        case 0:
            chunk = QByteArray(1, 'N') + QByteArray(data.data(), qsizetype(data.size()));
            break;
        case 1: {
            QByteArray stream = deflate(data, input.ConsumeIntegralInRange<int>(0, 9));
            switch (input.ConsumeIntegralInRange<int>(0, 5)) {
            case 0: // cut short: never a complete stream
                stream.chop(input.ConsumeIntegralInRange<qsizetype>(1, stream.size()));
                honest = false;
                break;
            case 1: // junk after the end
                stream.append(static_cast<char>(input.ConsumeIntegral<quint8>()));
                honest = false;
                break;
            case 2: { // a flipped bit: may or may not still be a valid stream
                const auto at = input.ConsumeIntegralInRange<qsizetype>(0, stream.size() - 1);
                stream[at] = static_cast<char>(stream.at(at) ^ (1 << input.ConsumeIntegralInRange<int>(0, 7)));
                break;
            }
            default:
                break;
            }
            chunk = QByteArray(1, 'Z') + stream;
            break;
        }
        case 2: {
            const char modes[] = {'E', 'F', '4', 'n', 'z', '\0'};
            chunk = QByteArray(1, modes[input.ConsumeIntegralInRange<int>(0, 5)]) + QByteArray(data.data(), qsizetype(data.size()));
            unsupported = true;
            break;
        }
        default:
            // A size field that lies, by a little or a lot.
            declared = input.ConsumeBool() ? declared + input.ConsumeIntegralInRange<quint32>(1, 3)
                                           : input.ConsumeIntegral<quint32>();
            if (declared == quint32(data.size()))
                declared += 1;
            chunk = QByteArray(1, input.ConsumeBool() ? 'N' : 'Z');
            chunk += chunk.front() == 'Z' ? deflate(data, 6) : QByteArray(data.data(), qsizetype(data.size()));
            honest = false;
            break;
        }
        appendU32(table, quint32(chunk.size()));
        appendU32(table, declared);
        const Md5 checksum = md5Of(chunk);
        table.append(reinterpret_cast<const char *>(checksum.data()), qsizetype(checksum.size()));
        body += chunk;
        content += QByteArray(data.data(), qsizetype(data.size()));
    }
    QByteArray header("BLTE");
    appendU32(header, quint32(12 + table.size()));
    header.append('\x0f');
    header.append('\0');
    header.append('\0');
    header.append(static_cast<char>(count));
    header += table;
    const QByteArray object = header + body;

    BlteExpected expected{md5Of(header), {}, {}, {}};
    if (input.ConsumeBool())
        expected.contentKey = md5Of(content);
    if (input.ConsumeBool())
        expected.encodedSize = quint64(object.size()) + (input.ConsumeBool() ? 0 : input.ConsumeIntegralInRange<quint64>(0, 2));
    if (input.ConsumeBool())
        expected.decodedSize = quint64(content.size()) + (input.ConsumeBool() ? 0 : input.ConsumeIntegralInRange<quint64>(0, 2));
    const auto decoded = decodeBlte(object, expected, fuzzLimits());
    checkDecoded(decoded, object.size());
    checkStreamedAgrees(object, expected, decoded);
    if (unsupported) {
        CHECK(!decoded);
    } else if (!honest) {
        CHECK(!decoded);
        CHECK(decoded.error().kind != ErrorKind::Unsupported);
    }
    // A flipped bit that zlib still accepted must have produced the right
    // bytes, because the Adler-32 trailer covers them, unless the flip hit
    // the trailer itself, which zlib then rejects.
    if (decoded) {
        CHECK(decoded->content == content);
    } else if (honest && !unsupported) {
        CHECK(decoded.error().kind == ErrorKind::Malformed || decoded.error().kind == ErrorKind::Mismatch);
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArray input(reinterpret_cast<const char *>(data), qsizetype(size));
    if (input.startsWith("BLTE")) {
        rawObject(input);
        return 0;
    }
    FuzzedDataProvider provider(data, size);
    scriptedObject(provider);
    return 0;
}
