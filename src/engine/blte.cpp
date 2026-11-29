// SPDX-License-Identifier: GPL-3.0-or-later
#include "blte.h"

#include <QScopeGuard>

#include <zlib.h>

#include <algorithm>
#include <limits>

#include "bytereader.h"

namespace tavern {

namespace {

constexpr quint8 tableFormat24 = 0x0f;
constexpr qsizetype tableRecordSize = 24;
// zlib's documented upper bound on how much deflate can expand ("the limit
// is 1032:1", https://zlib.net/zlib_tech.html). A zlib chunk declaring more
// output per input byte than this cannot be honest, so it is refused before
// any output is allocated; this ties every allocation to the object's real
// length, whatever its size fields say.
constexpr quint64 zlibMaxRatio = 1032;
// One inflate() call is given at most this much output space, so the counts
// passed to zlib (32-bit uInt) can never truncate.
constexpr qsizetype inflateStep = qsizetype(1) << 20;

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("BLTE: ") + message);
}

Error mismatch(const QString &message)
{
    return makeError(ErrorKind::Mismatch, QStringLiteral("BLTE: ") + message);
}

QString modeName(char mode)
{
    const auto byte = static_cast<quint8>(mode);
    QString name = byte >= 0x20 && byte < 0x7f ? QStringLiteral("'%1'").arg(QLatin1Char(mode))
                                               : QStringLiteral("0x%1").arg(byte, 2, 16, QLatin1Char('0'));
    switch (mode) {
    case 'E': name += QStringLiteral(" (encrypted)"); break;
    case 'F': name += QStringLiteral(" (nested BLTE frame)"); break;
    case '4': name += QStringLiteral(" (LZ4)"); break;
    default: break;
    }
    return name;
}

Status checkMode(char mode, qsizetype chunk)
{
    if (mode == 'N' || mode == 'Z')
        return {};
    return makeError(ErrorKind::Unsupported,
                     QStringLiteral("BLTE: chunk %1 uses mode %2, which this profile does not support")
                         .arg(chunk)
                         .arg(modeName(mode)));
}

// Inflates one complete zlib stream (header, deflate data, Adler-32 trailer)
// from `input`, appending at most `maxOutput` bytes to `output`. It is an
// error if the stream is cut short, is corrupt, would produce more than
// `maxOutput`, or is followed by unused input. The output grows in steps, so
// a stream that is honest about a small size never makes a large buffer;
// callers that know the exact size reserve it first, and then the steps
// stay inside that one allocation.
Status inflateZlib(QByteArrayView input, qsizetype maxOutput, QByteArray &output)
{
    if (input.size() > qsizetype(std::numeric_limits<uInt>::max()))
        return makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: a zlib stream is larger than zlib can take at once"));
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK)
        return makeError(ErrorKind::Malformed, QStringLiteral("BLTE: zlib could not start"));
    const auto end = qScopeGuard([&stream] { inflateEnd(&stream); });

    // zlib's input pointer is not const (z_const is off by default); it only
    // ever reads through it.
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());

    const qsizetype start = output.size();
    qsizetype produced = 0;
    for (;;) {
        if (produced == maxOutput) {
            // The output is full. The rest of the stream may still hold the
            // end-of-block code and the trailer, but no more data: offer one
            // spare byte and see whether zlib wants to write it.
            Bytef spare = 0;
            stream.next_out = &spare;
            stream.avail_out = 1;
            const int status = inflate(&stream, Z_NO_FLUSH);
            if (status == Z_STREAM_END && stream.avail_out == 1)
                break;
            if (stream.avail_out == 0)
                return mismatch(QStringLiteral("a zlib stream decodes to more than its declared %1 bytes").arg(maxOutput));
            if (status == Z_OK || status == Z_BUF_ERROR)
                return malformed(QStringLiteral("a zlib stream ends before its trailer"));
            return malformed(QStringLiteral("corrupt zlib stream (%1)").arg(QLatin1String(stream.msg ? stream.msg : "no detail")));
        }
        const qsizetype step = std::min({maxOutput - produced, std::max(produced, qsizetype(64 * 1024)), inflateStep});
        output.resize(start + produced + step);
        stream.next_out = reinterpret_cast<Bytef *>(output.data() + start + produced);
        stream.avail_out = static_cast<uInt>(step);
        const int status = inflate(&stream, Z_NO_FLUSH);
        produced += step - qsizetype(stream.avail_out);
        if (status == Z_STREAM_END)
            break;
        if (status == Z_OK)
            continue;
        if (status == Z_BUF_ERROR && stream.avail_out == 0)
            continue;
        output.resize(start + produced);
        if (status == Z_BUF_ERROR)
            return malformed(QStringLiteral("a zlib stream is cut short"));
        return malformed(QStringLiteral("corrupt zlib stream (%1)").arg(QLatin1String(stream.msg ? stream.msg : "no detail")));
    }
    output.resize(start + produced);
    if (stream.avail_in != 0)
        return malformed(QStringLiteral("%1 bytes follow the end of a zlib stream").arg(stream.avail_in));
    return {};
}

struct TableEntry {
    quint32 encodedSize = 0;
    quint32 decodedSize = 0;
    Md5 checksum{};
};

// The headerless variant: one chunk from byte 8 to the end, no table, no
// chunk checksum; the encoding key covers the whole object.
Result<BlteObject> decodeHeaderless(QByteArrayView object, const BlteExpected &expected, const BlteLimits &limits)
{
    if (md5Of(object) != expected.encodingKey)
        return mismatch(QStringLiteral("the object's MD5 %1 is not its encoding key %2")
                            .arg(toHex(md5Of(object)), toHex(expected.encodingKey)));
    const QByteArrayView chunk = object.sliced(8);
    if (chunk.isEmpty())
        return malformed(QStringLiteral("the headerless object has no chunk"));
    const char mode = chunk.front();
    const Status modeOk = checkMode(mode, 0);
    if (!modeOk)
        return modeOk.error();
    const QByteArrayView payload = chunk.sliced(1);
    BlteObject result;
    if (mode == 'N') {
        if (expected.decodedSize && *expected.decodedSize != quint64(payload.size()))
            return mismatch(QStringLiteral("the content is %1 bytes, expected %2").arg(payload.size()).arg(*expected.decodedSize));
        if (payload.size() > limits.maxDecodedSize)
            return makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: the content is larger than the limit"));
        result.content = payload.toByteArray();
    } else {
        // Without a table the decoded size is not stated, so the bound is
        // what the caller expects, else the limit, and never more than zlib
        // can produce from this input.
        quint64 bound = std::min(quint64(limits.maxDecodedSize), quint64(payload.size()) * zlibMaxRatio);
        if (expected.decodedSize) {
            if (*expected.decodedSize > bound)
                return makeError(ErrorKind::TooLarge,
                                 QStringLiteral("BLTE: the expected %1 bytes cannot come from this object").arg(*expected.decodedSize));
            bound = *expected.decodedSize;
        }
        const Status inflated = inflateZlib(payload, static_cast<qsizetype>(bound), result.content);
        if (!inflated)
            return inflated.error();
        if (expected.decodedSize && quint64(result.content.size()) != *expected.decodedSize)
            return mismatch(QStringLiteral("the content is %1 bytes, expected %2").arg(result.content.size()).arg(*expected.decodedSize));
    }
    if (!std::in_range<quint32>(chunk.size()) || !std::in_range<quint32>(result.content.size()))
        return makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: the headerless chunk is larger than 4 GiB"));
    result.chunks.append(BlteChunk{mode, static_cast<quint32>(chunk.size()), static_cast<quint32>(result.content.size())});
    return result;
}

// The last step of both variants: the content key, when the caller gave one.
Result<BlteObject> checkContentKey(Result<BlteObject> decoded, const BlteExpected &expected)
{
    if (!decoded || !expected.contentKey)
        return decoded;
    const Md5 contentKey = md5Of(decoded->content);
    if (contentKey != *expected.contentKey)
        return mismatch(QStringLiteral("the content's MD5 %1 is not the content key %2")
                            .arg(toHex(contentKey), toHex(*expected.contentKey)));
    return decoded;
}

} // namespace

Result<BlteObject> decodeBlte(QByteArrayView object, const BlteExpected &expected, const BlteLimits &limits)
{
    if (expected.encodedSize && *expected.encodedSize != quint64(object.size()))
        return mismatch(QStringLiteral("the object is %1 bytes, expected %2").arg(object.size()).arg(*expected.encodedSize));

    ByteReader reader(object);
    const auto magic = reader.bytes(4);
    const auto headerSize = reader.u32be();
    if (!magic || !headerSize)
        return malformed(QStringLiteral("the object is shorter than the 8-byte prefix"));
    if (*magic != QByteArrayView("BLTE"))
        return malformed(QStringLiteral("the object does not start with 'BLTE'"));
    if (*headerSize == 0)
        return checkContentKey(decodeHeaderless(object, expected, limits), expected);

    const auto format = reader.u8();
    const auto count = reader.uintBe(3);
    if (!format || !count)
        return malformed(QStringLiteral("the header is cut short"));
    if (*format != tableFormat24)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("BLTE: chunk table format 0x%1 is not supported (only 0x0f)").arg(*format, 2, 16, QLatin1Char('0')));
    if (*count == 0)
        return malformed(QStringLiteral("the chunk table is empty"));
    // count < 2^24, so this product cannot overflow 64 bits.
    if (quint64(*headerSize) != 12 + quint64(tableRecordSize) * *count)
        return malformed(QStringLiteral("the header size %1 does not fit %2 chunks").arg(*headerSize).arg(*count));
    if (quint64(*headerSize) > quint64(object.size()))
        return malformed(QStringLiteral("the header is %1 bytes, longer than the object").arg(*headerSize));

    QList<TableEntry> entries;
    entries.reserve(static_cast<qsizetype>(*count));
    quint64 encodedTotal = 0;
    quint64 decodedTotal = 0;
    for (quint64 i = 0; i < *count; ++i) {
        const auto encodedSize = reader.u32be();
        const auto decodedSize = reader.u32be();
        const auto checksum = reader.array<16>();
        if (!encodedSize || !decodedSize || !checksum)
            return malformed(QStringLiteral("the chunk table is cut short"));
        if (*encodedSize == 0)
            return malformed(QStringLiteral("chunk %1 has no bytes, not even its mode").arg(i));
        // At most 2^24 chunks of at most 2^32 bytes each: neither total can
        // overflow 64 bits.
        encodedTotal += *encodedSize;
        decodedTotal += *decodedSize;
        entries.append(TableEntry{*encodedSize, *decodedSize, *checksum});
    }
    if (quint64(*headerSize) + encodedTotal != quint64(object.size()))
        return malformed(QStringLiteral("the header and chunks cover %1 bytes, but the object has %2")
                             .arg(quint64(*headerSize) + encodedTotal)
                             .arg(object.size()));

    const Md5 encodingKey = md5Of(object.first(*headerSize));
    if (encodingKey != expected.encodingKey)
        return mismatch(QStringLiteral("the header's MD5 %1 is not the encoding key %2")
                            .arg(toHex(encodingKey), toHex(expected.encodingKey)));
    if (expected.decodedSize && decodedTotal != *expected.decodedSize)
        return mismatch(QStringLiteral("the chunks declare %1 bytes of content, expected %2").arg(decodedTotal).arg(*expected.decodedSize));
    if (decodedTotal > quint64(limits.maxDecodedSize))
        return makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: the chunks declare %1 bytes of content, more than the limit of %2")
                                                  .arg(decodedTotal)
                                                  .arg(limits.maxDecodedSize));

    // Every chunk is checked before the output is allocated, so a corrupt or
    // dishonest object costs no more memory than its own length.
    QList<QByteArrayView> chunks;
    chunks.reserve(entries.size());
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const TableEntry &entry = entries.at(i);
        const auto chunk = reader.bytes(entry.encodedSize);
        if (!chunk)
            return malformed(QStringLiteral("chunk %1 runs past the end of the object").arg(i));
        if (md5Of(*chunk) != entry.checksum)
            return mismatch(QStringLiteral("chunk %1 does not match its checksum").arg(i));
        const char mode = chunk->front();
        const Status modeOk = checkMode(mode, i);
        if (!modeOk)
            return modeOk.error();
        if (mode == 'N' && quint64(entry.decodedSize) != quint64(entry.encodedSize) - 1)
            return malformed(QStringLiteral("stored chunk %1 declares %2 bytes but holds %3")
                                 .arg(i)
                                 .arg(entry.decodedSize)
                                 .arg(entry.encodedSize - 1));
        if (mode == 'Z' && quint64(entry.decodedSize) > quint64(entry.encodedSize) * zlibMaxRatio)
            return malformed(QStringLiteral("zlib chunk %1 declares %2 bytes from %3, more than zlib can produce")
                                 .arg(i)
                                 .arg(entry.decodedSize)
                                 .arg(entry.encodedSize));
        chunks.append(*chunk);
    }

    BlteObject result;
    result.headerSize = *headerSize;
    // decodedTotal <= maxDecodedSize, a qint64, so it fits qsizetype.
    result.content.reserve(static_cast<qsizetype>(decodedTotal));
    for (qsizetype i = 0; i < chunks.size(); ++i) {
        const TableEntry &entry = entries.at(i);
        const QByteArrayView payload = chunks.at(i).sliced(1);
        const char mode = chunks.at(i).front();
        if (mode == 'N') {
            result.content.append(payload);
        } else {
            const qsizetype before = result.content.size();
            const Status inflated = inflateZlib(payload, qsizetype(entry.decodedSize), result.content);
            if (!inflated)
                return inflated.error().within(QStringLiteral("chunk %1").arg(i));
            if (result.content.size() - before != qsizetype(entry.decodedSize))
                return mismatch(QStringLiteral("zlib chunk %1 decodes to %2 bytes, declared %3")
                                    .arg(i)
                                    .arg(result.content.size() - before)
                                    .arg(entry.decodedSize));
        }
        result.chunks.append(BlteChunk{mode, entry.encodedSize, entry.decodedSize});
    }

    return checkContentKey(std::move(result), expected);
}

} // namespace tavern
