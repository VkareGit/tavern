// SPDX-License-Identifier: GPL-3.0-or-later
#include "bltestream.h"

#include <zlib.h>

#include <algorithm>
#include <limits>

namespace tavern {

namespace {

constexpr quint8 tableFormat24 = 0x0f;
constexpr quint32 tableRecordSize = 24;
// zlib's documented upper bound on deflate's expansion, as in blte.cpp.
constexpr quint64 zlibMaxRatio = 1032;

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("BLTE: ") + message);
}

Error mismatch(const QString &message)
{
    return makeError(ErrorKind::Mismatch, QStringLiteral("BLTE: ") + message);
}

Md5 toMd5(const QByteArray &digest)
{
    Md5 key{};
    for (qsizetype i = 0; i < qsizetype(key.size()) && i < digest.size(); ++i)
        key[static_cast<std::size_t>(i)] = static_cast<quint8>(digest.at(i));
    return key;
}

quint32 readBe(const QByteArray &data, qsizetype at, int width)
{
    quint32 value = 0;
    for (int i = 0; i < width; ++i)
        value = (value << 8) | static_cast<quint8>(data.at(at + i));
    return value;
}

Status checkMode(char mode, qsizetype chunk)
{
    if (mode == 'N' || mode == 'Z')
        return {};
    const auto byte = static_cast<quint8>(mode);
    QString name = byte >= 0x20 && byte < 0x7f ? QStringLiteral("'%1'").arg(QLatin1Char(mode))
                                               : QStringLiteral("0x%1").arg(byte, 2, 16, QLatin1Char('0'));
    return makeError(ErrorKind::Unsupported,
                     QStringLiteral("BLTE: chunk %1 uses mode %2, which this profile does not support").arg(chunk).arg(name));
}

} // namespace

ContentSink::~ContentSink() = default;

Status MemorySink::write(QByteArrayView bytes)
{
    content.append(bytes);
    return {};
}

struct BlteStreamDecoder::Inflater {
    z_stream stream{};
    bool started = false;
    bool ended = false;

    ~Inflater()
    {
        if (started)
            inflateEnd(&stream);
    }
};

BlteStreamDecoder::BlteStreamDecoder(BlteExpected expected, ContentSink &sink, BlteLimits limits)
    : m_expected(std::move(expected)), m_sink(sink), m_limits(limits)
{
}

BlteStreamDecoder::~BlteStreamDecoder() = default;

Status BlteStreamDecoder::fail(Error error)
{
    if (!m_error)
        m_error = std::move(error);
    m_inflater.reset();
    return *m_error;
}

Status BlteStreamDecoder::deliver(QByteArrayView content)
{
    if (content.isEmpty())
        return {};
    m_contentHash.addData(content);
    m_produced += quint64(content.size());
    const Status written = m_sink.write(content);
    if (!written)
        return fail(written.error());
    return {};
}

Status BlteStreamDecoder::feed(QByteArrayView bytes)
{
    if (m_error)
        return *m_error;
    if (m_finished)
        return fail(malformed(QStringLiteral("bytes fed after finish()")));
    if (bytes.isEmpty())
        return {};
    const quint64 total = m_consumed + quint64(bytes.size());
    if (m_expected.encodedSize && total > *m_expected.encodedSize)
        return fail(mismatch(QStringLiteral("the object is longer than the expected %1 bytes").arg(*m_expected.encodedSize)));

    while (!bytes.isEmpty()) {
        switch (m_stage) {
        case Stage::Prefix: {
            const qsizetype take = std::min(bytes.size(), 8 - m_header.size());
            m_header.append(bytes.first(take));
            m_consumed += quint64(take);
            bytes = bytes.sliced(take);
            if (m_header.size() < 8)
                break;
            if (!m_header.startsWith("BLTE"))
                return fail(malformed(QStringLiteral("the object does not start with 'BLTE'")));
            m_headerSize = readBe(m_header, 4, 4);
            if (m_headerSize == 0) {
                m_objectHash.addData(m_header);
                m_stage = Stage::Headerless;
                break;
            }
            if (m_headerSize < 12 + tableRecordSize)
                return fail(malformed(QStringLiteral("the header size %1 cannot hold a chunk table").arg(m_headerSize)));
            if (m_headerSize > maxHeaderSize)
                return fail(makeError(ErrorKind::TooLarge,
                                      QStringLiteral("BLTE: a header of %1 bytes is beyond the streaming limit").arg(m_headerSize)));
            if (m_expected.encodedSize && m_headerSize > *m_expected.encodedSize)
                return fail(malformed(QStringLiteral("the header is %1 bytes, longer than the object").arg(m_headerSize)));
            m_stage = Stage::Table;
            break;
        }
        case Stage::Table: {
            // The first four bytes after the prefix say whether the declared
            // length is possible, before the rest is collected.
            const qsizetype take = std::min(bytes.size(), qsizetype(m_headerSize) - m_header.size());
            m_header.append(bytes.first(take));
            m_consumed += quint64(take);
            bytes = bytes.sliced(take);
            if (m_header.size() >= 12 && m_header.size() - take < 12) {
                const auto format = static_cast<quint8>(m_header.at(8));
                const quint32 count = readBe(m_header, 9, 3);
                if (format != tableFormat24)
                    return fail(makeError(ErrorKind::Unsupported,
                                          QStringLiteral("BLTE: chunk table format 0x%1 is not supported (only 0x0f)")
                                              .arg(format, 2, 16, QLatin1Char('0'))));
                if (count == 0)
                    return fail(malformed(QStringLiteral("the chunk table is empty")));
                if (quint64(m_headerSize) != 12 + quint64(tableRecordSize) * count)
                    return fail(malformed(QStringLiteral("the header size %1 does not fit %2 chunks").arg(m_headerSize).arg(count)));
            }
            if (m_header.size() == qsizetype(m_headerSize)) {
                const Status table = takeTable();
                if (!table)
                    return table;
            }
            break;
        }
        case Stage::Chunks: {
            const Entry &entry = m_entries.at(m_chunk);
            const qsizetype take = qsizetype(std::min(quint64(bytes.size()), quint64(entry.encodedSize) - m_chunkIn));
            const Status chunk = chunkBytes(bytes.first(take));
            if (!chunk)
                return chunk;
            m_consumed += quint64(take);
            bytes = bytes.sliced(take);
            if (m_chunkIn == entry.encodedSize) {
                const Status ended = endChunk();
                if (!ended)
                    return ended;
            }
            break;
        }
        case Stage::Headerless: {
            m_objectHash.addData(bytes);
            QByteArrayView payload = bytes;
            if (m_chunkIn == 0) {
                m_mode = bytes.front();
                const Status mode = checkMode(m_mode, 0);
                if (!mode)
                    return fail(mode.error());
                payload = bytes.sliced(1);
                if (m_mode == 'Z') {
                    m_inflater = std::make_unique<Inflater>();
                    if (inflateInit(&m_inflater->stream) != Z_OK)
                        return fail(malformed(QStringLiteral("zlib could not start")));
                    m_inflater->started = true;
                }
            }
            m_chunkIn += quint64(bytes.size());
            m_consumed += quint64(bytes.size());
            if (!std::in_range<quint32>(m_chunkIn))
                return fail(makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: the headerless chunk is larger than 4 GiB")));
            // Without a table the content's size is not stated: the bound
            // is what the caller expects, else the limit.
            const quint64 bound = m_expected.decodedSize ? *m_expected.decodedSize : quint64(m_limits.maxDecodedSize);
            if (m_mode == 'N') {
                if (m_produced + quint64(payload.size()) > quint64(m_limits.maxDecodedSize))
                    return fail(makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: the content is larger than the limit")));
                if (m_expected.decodedSize && m_produced + quint64(payload.size()) > *m_expected.decodedSize)
                    return fail(mismatch(QStringLiteral("the content is longer than the expected %1 bytes").arg(*m_expected.decodedSize)));
                const Status written = deliver(payload);
                if (!written)
                    return written;
            } else {
                const Status inflated = inflateSome(payload, std::min(bound, quint64(m_limits.maxDecodedSize)),
                                                    QStringLiteral("the headerless chunk"));
                if (!inflated)
                    return inflated;
            }
            bytes = {};
            break;
        }
        case Stage::Done:
            return fail(malformed(QStringLiteral("bytes follow the last chunk")));
        }
    }
    return {};
}

Status BlteStreamDecoder::takeTable()
{
    const Md5 encodingKey = md5Of(m_header);
    const quint32 count = readBe(m_header, 9, 3);
    quint64 encodedTotal = 0;
    quint64 decodedTotal = 0;
    m_entries.reserve(qsizetype(count));
    for (quint32 i = 0; i < count; ++i) {
        const qsizetype at = 12 + qsizetype(tableRecordSize) * qsizetype(i);
        Entry entry;
        entry.encodedSize = readBe(m_header, at, 4);
        entry.decodedSize = readBe(m_header, at + 4, 4);
        for (std::size_t b = 0; b < entry.checksum.size(); ++b)
            entry.checksum[b] = static_cast<quint8>(m_header.at(at + 8 + qsizetype(b)));
        if (entry.encodedSize == 0)
            return fail(malformed(QStringLiteral("chunk %1 has no bytes, not even its mode").arg(i)));
        encodedTotal += entry.encodedSize;
        decodedTotal += entry.decodedSize;
        m_entries.append(entry);
    }
    if (m_expected.encodedSize && quint64(m_headerSize) + encodedTotal != *m_expected.encodedSize)
        return fail(malformed(QStringLiteral("the header and chunks cover %1 bytes, but the object has %2")
                                  .arg(quint64(m_headerSize) + encodedTotal)
                                  .arg(*m_expected.encodedSize)));
    if (encodingKey != m_expected.encodingKey)
        return fail(mismatch(QStringLiteral("the header's MD5 %1 is not the encoding key %2")
                                 .arg(toHex(encodingKey), toHex(m_expected.encodingKey))));
    if (m_expected.decodedSize && decodedTotal != *m_expected.decodedSize)
        return fail(mismatch(
            QStringLiteral("the chunks declare %1 bytes of content, expected %2").arg(decodedTotal).arg(*m_expected.decodedSize)));
    if (decodedTotal > quint64(m_limits.maxDecodedSize))
        return fail(makeError(ErrorKind::TooLarge, QStringLiteral("BLTE: the chunks declare %1 bytes of content, more than the limit of %2")
                                                       .arg(decodedTotal)
                                                       .arg(m_limits.maxDecodedSize)));
    m_stage = Stage::Chunks;
    m_chunk = 0;
    m_chunkIn = 0;
    return {};
}

Status BlteStreamDecoder::startChunk(char mode)
{
    const Entry &entry = m_entries.at(m_chunk);
    const Status modeOk = checkMode(mode, m_chunk);
    if (!modeOk)
        return fail(modeOk.error());
    if (mode == 'N' && quint64(entry.decodedSize) != quint64(entry.encodedSize) - 1)
        return fail(malformed(QStringLiteral("stored chunk %1 declares %2 bytes but holds %3")
                                  .arg(m_chunk)
                                  .arg(entry.decodedSize)
                                  .arg(entry.encodedSize - 1)));
    if (mode == 'Z') {
        if (quint64(entry.decodedSize) > quint64(entry.encodedSize) * zlibMaxRatio)
            return fail(malformed(QStringLiteral("zlib chunk %1 declares %2 bytes from %3, more than zlib can produce")
                                      .arg(m_chunk)
                                      .arg(entry.decodedSize)
                                      .arg(entry.encodedSize)));
        m_inflater = std::make_unique<Inflater>();
        if (inflateInit(&m_inflater->stream) != Z_OK)
            return fail(malformed(QStringLiteral("zlib could not start")));
        m_inflater->started = true;
    }
    m_mode = mode;
    m_chunkOut = 0;
    return {};
}

Status BlteStreamDecoder::chunkBytes(QByteArrayView bytes)
{
    if (bytes.isEmpty())
        return {};
    m_chunkHash.addData(bytes);
    QByteArrayView payload = bytes;
    if (m_chunkIn == 0) {
        const Status started = startChunk(bytes.front());
        if (!started)
            return started;
        payload = bytes.sliced(1);
    }
    m_chunkIn += quint64(bytes.size());
    if (m_mode == 'N')
        return deliver(payload);
    return inflateSome(payload, m_entries.at(m_chunk).decodedSize, QStringLiteral("zlib chunk %1").arg(m_chunk));
}

// Inflates `input`, the next bytes of the stream in progress, producing at
// most `limit` bytes for the whole stream. Bytes after the stream's end are
// an error; so is output past the limit, which is detected by offering one
// spare byte once the limit is reached.
Status BlteStreamDecoder::inflateSome(QByteArrayView input, quint64 limit, const QString &what)
{
    if (input.isEmpty())
        return {};
    Inflater &z = *m_inflater;
    if (z.ended)
        return fail(malformed(QStringLiteral("%1: %2 bytes follow the end of a zlib stream").arg(what).arg(input.size())));
    if (m_output.size() != outputStep)
        m_output.resize(outputStep);
    // zlib's input pointer is not const; it only reads through it. Pieces
    // come from the network in at most a few MB, but stay below uInt anyway.
    while (!input.isEmpty()) {
        const qsizetype piece = std::min(input.size(), qsizetype(1) << 30);
        z.stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.data()));
        z.stream.avail_in = static_cast<uInt>(piece);
        while (z.stream.avail_in > 0) {
            const quint64 room = limit - std::min(limit, m_chunkOut);
            const bool spare = room == 0;
            const qsizetype space = spare ? 1 : qsizetype(std::min(room, quint64(outputStep)));
            z.stream.next_out = reinterpret_cast<Bytef *>(m_output.data());
            z.stream.avail_out = static_cast<uInt>(space);
            const int status = inflate(&z.stream, Z_NO_FLUSH);
            const qsizetype made = space - qsizetype(z.stream.avail_out);
            if (spare && made > 0)
                return fail(mismatch(QStringLiteral("%1 decodes to more than its declared %2 bytes").arg(what).arg(limit)));
            if (made > 0) {
                m_chunkOut += quint64(made);
                const Status written = deliver(QByteArrayView(m_output).first(made));
                if (!written)
                    return written;
            }
            if (status == Z_STREAM_END) {
                z.ended = true;
                if (z.stream.avail_in != 0)
                    return fail(malformed(QStringLiteral("%1: %2 bytes follow the end of a zlib stream").arg(what).arg(z.stream.avail_in)));
                break;
            }
            if (status == Z_OK || (status == Z_BUF_ERROR && z.stream.avail_out == 0))
                continue;
            if (status == Z_BUF_ERROR)
                return fail(malformed(QStringLiteral("%1: zlib makes no progress").arg(what)));
            return fail(malformed(QStringLiteral("%1: corrupt zlib stream (%2)")
                                      .arg(what, QLatin1String(z.stream.msg ? z.stream.msg : "no detail"))));
        }
        input = input.sliced(piece);
        if (z.ended && !input.isEmpty())
            return fail(malformed(QStringLiteral("%1: %2 bytes follow the end of a zlib stream").arg(what).arg(input.size())));
    }
    return {};
}

Status BlteStreamDecoder::endChunk()
{
    const Entry &entry = m_entries.at(m_chunk);
    if (toMd5(m_chunkHash.result()) != entry.checksum)
        return fail(mismatch(QStringLiteral("chunk %1 does not match its checksum").arg(m_chunk)));
    m_chunkHash.reset();
    if (m_mode == 'Z') {
        if (!m_inflater->ended)
            return fail(malformed(QStringLiteral("zlib chunk %1: a zlib stream is cut short").arg(m_chunk)));
        if (m_chunkOut != entry.decodedSize)
            return fail(mismatch(QStringLiteral("zlib chunk %1 decodes to %2 bytes, declared %3")
                                     .arg(m_chunk)
                                     .arg(m_chunkOut)
                                     .arg(entry.decodedSize)));
        m_inflater.reset();
    }
    m_chunks.append(BlteChunk{m_mode, entry.encodedSize, entry.decodedSize});
    ++m_chunk;
    m_chunkIn = 0;
    if (m_chunk == m_entries.size())
        m_stage = Stage::Done;
    return {};
}

Status BlteStreamDecoder::finishHeaderless()
{
    if (m_chunkIn == 0)
        return fail(malformed(QStringLiteral("the headerless object has no chunk")));
    const Md5 key = toMd5(m_objectHash.result());
    if (key != m_expected.encodingKey)
        return fail(mismatch(QStringLiteral("the object's MD5 %1 is not its encoding key %2").arg(toHex(key), toHex(m_expected.encodingKey))));
    if (m_mode == 'Z' && !m_inflater->ended)
        return fail(malformed(QStringLiteral("the headerless chunk: a zlib stream is cut short")));
    if (m_mode == 'Z' && m_expected.decodedSize && *m_expected.decodedSize > quint64(m_chunkIn - 1) * zlibMaxRatio)
        return fail(makeError(ErrorKind::TooLarge,
                              QStringLiteral("BLTE: the expected %1 bytes cannot come from this object").arg(*m_expected.decodedSize)));
    if (m_expected.decodedSize && m_produced != *m_expected.decodedSize)
        return fail(mismatch(QStringLiteral("the content is %1 bytes, expected %2").arg(m_produced).arg(*m_expected.decodedSize)));
    m_inflater.reset();
    m_chunks.append(BlteChunk{m_mode, static_cast<quint32>(m_chunkIn), static_cast<quint32>(m_produced)});
    m_stage = Stage::Done;
    return {};
}

Result<BlteSummary> BlteStreamDecoder::finish()
{
    if (m_error)
        return *m_error;
    if (m_finished)
        return fail(malformed(QStringLiteral("finish() called twice"))).error();
    m_finished = true;
    if (m_expected.encodedSize && m_consumed != *m_expected.encodedSize)
        return fail(mismatch(QStringLiteral("the object is %1 bytes, expected %2").arg(m_consumed).arg(*m_expected.encodedSize))).error();
    switch (m_stage) {
    case Stage::Prefix:
        return fail(malformed(QStringLiteral("the object is shorter than the 8-byte prefix"))).error();
    case Stage::Table:
        return fail(malformed(QStringLiteral("the header is cut short"))).error();
    case Stage::Chunks:
        return fail(malformed(QStringLiteral("chunk %1 runs past the end of the object").arg(m_chunk))).error();
    case Stage::Headerless: {
        const Status done = finishHeaderless();
        if (!done)
            return done.error();
        break;
    }
    case Stage::Done:
        break;
    }
    BlteSummary summary;
    summary.headerSize = m_headerSize;
    summary.chunks = m_chunks;
    summary.encodedSize = m_consumed;
    summary.contentSize = m_produced;
    summary.contentKey = toMd5(m_contentHash.result());
    if (m_expected.contentKey && summary.contentKey != *m_expected.contentKey)
        return fail(mismatch(QStringLiteral("the content's MD5 %1 is not the content key %2")
                                 .arg(toHex(summary.contentKey), toHex(*m_expected.contentKey)))).error();
    return summary;
}

Result<BlteSummary> decodeBlteStreamed(QByteArrayView object, const BlteExpected &expected, ContentSink &sink,
                                       const BlteLimits &limits, qsizetype step)
{
    BlteStreamDecoder decoder(expected, sink, limits);
    if (step <= 0)
        step = std::max<qsizetype>(object.size(), 1);
    for (qsizetype at = 0; at < object.size(); at += step) {
        const Status fed = decoder.feed(object.sliced(at, std::min(step, object.size() - at)));
        if (!fed)
            return fed.error();
    }
    return decoder.finish();
}

} // namespace tavern
