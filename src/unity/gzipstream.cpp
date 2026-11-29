// SPDX-License-Identifier: GPL-3.0-or-later
#include "gzipstream.h"

#include <zlib.h>

#include <vector>

#include "bytereader.h"

namespace tavern::unity {

namespace {

constexpr quint8 flagText = 0x01;
constexpr quint8 flagHeaderCrc = 0x02;
constexpr quint8 flagExtra = 0x04;
constexpr quint8 flagName = 0x08;
constexpr quint8 flagComment = 0x10;
constexpr quint8 flagReserved = 0xe0;

// zlib takes at most a uInt of input per call; pieces are cut to this.
constexpr qsizetype maxInflateInput = qsizetype(1) << 20;
constexpr std::size_t outputBuffer = std::size_t(256) * 1024;

Error malformed(const QString &message) { return makeError(ErrorKind::Malformed, message); }

// A zero-terminated field of at most `maxBytes` bytes (the zero not
// counted): true when it was skipped, false when more bytes are needed.
Result<bool> skipZeroTerminated(ByteReader &reader, qsizetype maxBytes, const char *what)
{
    const qsizetype window = std::min(reader.remaining(), maxBytes + 1);
    auto slice = reader.slice(reader.offset(), window);
    if (!slice)
        return false;
    const auto text = slice->cString();
    if (!text) {
        if (window == maxBytes + 1)
            return makeError(ErrorKind::TooLarge, QStringLiteral("gzip: the %1 is longer than %2 bytes")
                                                      .arg(QLatin1String(what))
                                                      .arg(maxBytes));
        return false;
    }
    if (!reader.skip(text->size() + 1))
        return false;
    return true;
}

} // namespace

Result<std::optional<qsizetype>> parseGzipHeader(QByteArrayView bytes, const GzipLimits &limits)
{
    const std::optional<qsizetype> needMore;
    ByteReader reader(bytes);
    const auto id1 = reader.u8();
    if (!id1)
        return needMore;
    if (*id1 != 0x1f)
        return malformed(QStringLiteral("gzip: no 1f 8b magic"));
    const auto id2 = reader.u8();
    if (!id2)
        return needMore;
    if (*id2 != 0x8b)
        return malformed(QStringLiteral("gzip: no 1f 8b magic"));
    const auto method = reader.u8();
    const auto flags = reader.u8();
    if (!method || !flags)
        return needMore;
    if (*method != 8)
        return makeError(ErrorKind::Unsupported, QStringLiteral("gzip: compression method %1, only deflate (8)").arg(*method));
    if ((*flags & flagReserved) != 0)
        return malformed(QStringLiteral("gzip: reserved flag bits set (0x%1)").arg(*flags, 2, 16, QLatin1Char('0')));
    Q_UNUSED(flagText); // FTEXT is only a hint for the reader.
    // MTIME (4), XFL (1), OS (1): not needed.
    if (!reader.skip(6))
        return needMore;
    if (*flags & flagExtra) {
        const auto length = reader.u16le();
        if (!length || !reader.skip(*length))
            return needMore;
    }
    if (*flags & flagName) {
        auto skipped = skipZeroTerminated(reader, limits.maxNameBytes, "file name");
        if (!skipped)
            return skipped.error();
        if (!*skipped)
            return needMore;
    }
    if (*flags & flagComment) {
        auto skipped = skipZeroTerminated(reader, limits.maxNameBytes, "comment");
        if (!skipped)
            return skipped.error();
        if (!*skipped)
            return needMore;
    }
    if (*flags & flagHeaderCrc) {
        const qsizetype covered = reader.offset();
        const auto crc16 = reader.u16le();
        if (!crc16)
            return needMore;
        const auto crc = static_cast<quint32>(crc32(0, reinterpret_cast<const Bytef *>(bytes.data()), static_cast<uInt>(covered)));
        if ((crc & 0xffffu) != *crc16)
            return makeError(ErrorKind::Mismatch, QStringLiteral("gzip: the header CRC does not match"));
    }
    if (reader.offset() > limits.maxHeaderBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("gzip: header longer than %1 bytes").arg(limits.maxHeaderBytes));
    return std::optional<qsizetype>(reader.offset());
}

struct GzipDecoder::State {
    enum class Phase { Header, Body, Trailer, Done };

    GzipLimits limits;
    Phase phase = Phase::Header;
    // Header or trailer bytes that arrived in an earlier piece.
    QByteArray pending;
    z_stream stream{};
    bool streamReady = false;
    quint32 crc = 0;
    quint64 output = 0;
    std::vector<Bytef> buffer = std::vector<Bytef>(outputBuffer);
    std::optional<Error> failure;

    ~State()
    {
        if (streamReady)
            inflateEnd(&stream);
    }

    Status step(QByteArrayView input, const ByteSink &sink);
    Result<qsizetype> inflatePiece(QByteArrayView piece, const ByteSink &sink);
    Status checkTrailer();
};

GzipDecoder::GzipDecoder(GzipLimits limits) : m(std::make_unique<State>())
{
    m->limits = limits;
    m->crc = static_cast<quint32>(crc32(0, nullptr, 0));
    // Raw deflate (negative window bits): the gzip framing is read above.
    if (inflateInit2(&m->stream, -MAX_WBITS) == Z_OK)
        m->streamReady = true;
    else
        m->failure = malformed(QStringLiteral("gzip: zlib could not start"));
}

GzipDecoder::~GzipDecoder() = default;

bool GzipDecoder::done() const { return m->phase == State::Phase::Done && !m->failure; }
quint64 GzipDecoder::outputSize() const { return m->output; }

Status GzipDecoder::feed(QByteArrayView input, const ByteSink &sink)
{
    if (m->failure)
        return *m->failure;
    Status status = m->step(input, sink);
    if (!status)
        m->failure = status.error();
    return status;
}

Status GzipDecoder::finish()
{
    if (m->failure)
        return *m->failure;
    switch (m->phase) {
    case State::Phase::Done:
        return {};
    case State::Phase::Header:
        m->failure = malformed(QStringLiteral("gzip: the stream ends inside the header"));
        break;
    case State::Phase::Body:
        m->failure = malformed(QStringLiteral("gzip: the stream ends inside the compressed data"));
        break;
    case State::Phase::Trailer:
        m->failure = malformed(QStringLiteral("gzip: the stream ends inside the trailer"));
        break;
    }
    return *m->failure;
}

Status GzipDecoder::State::step(QByteArrayView input, const ByteSink &sink)
{
    ByteReader in(input);
    while (!in.atEnd()) {
        switch (phase) {
        case Phase::Header: {
            const auto rest = in.bytes(in.remaining());
            if (!rest)
                return malformed(QStringLiteral("gzip: input view broke"));
            pending.append(*rest);
            auto header = parseGzipHeader(pending, limits);
            if (!header)
                return header.error();
            if (!*header) {
                if (pending.size() >= limits.maxHeaderBytes)
                    return makeError(ErrorKind::TooLarge,
                                     QStringLiteral("gzip: header longer than %1 bytes").arg(limits.maxHeaderBytes));
                return {};
            }
            // What followed the header in the same piece is compressed data;
            // the phase is no longer Header, so this recursion is one level.
            const QByteArray body = pending.sliced(**header);
            pending.clear();
            phase = Phase::Body;
            return step(body, sink);
        }
        case Phase::Body: {
            const qsizetype length = std::min(in.remaining(), maxInflateInput);
            auto ahead = in.slice(in.offset(), length);
            const auto piece = ahead ? ahead->bytes(length) : std::nullopt;
            if (!piece)
                return malformed(QStringLiteral("gzip: input view broke"));
            auto used = inflatePiece(*piece, sink);
            if (!used)
                return used.error();
            if (!in.skip(*used))
                return malformed(QStringLiteral("gzip: input view broke"));
            break;
        }
        case Phase::Trailer: {
            const qsizetype wanted = std::min(in.remaining(), 8 - pending.size());
            const auto bytes = in.bytes(wanted);
            if (!bytes)
                return malformed(QStringLiteral("gzip: input view broke"));
            pending.append(*bytes);
            if (pending.size() == 8) {
                const Status trailer = checkTrailer();
                if (!trailer)
                    return trailer;
                phase = Phase::Done;
            }
            break;
        }
        case Phase::Done:
            return malformed(QStringLiteral("gzip: %1 bytes after the end of the stream (a second member or garbage)")
                                 .arg(in.remaining()));
        }
    }
    return {};
}

Result<qsizetype> GzipDecoder::State::inflatePiece(QByteArrayView piece, const ByteSink &sink)
{
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(piece.data()));
    stream.avail_in = static_cast<uInt>(piece.size());
    for (;;) {
        stream.next_out = buffer.data();
        stream.avail_out = static_cast<uInt>(buffer.size());
        const int status = inflate(&stream, Z_NO_FLUSH);
        // The bytes decoded before an error or before the cap are handed
        // over first, so the sink sees the same stream however the input
        // was cut into pieces (the fuzz harness checks exactly that), and
        // a sink error that comes earlier in the stream wins.
        const std::size_t produced = buffer.size() - stream.avail_out;
        const std::size_t room = std::size_t(std::min<quint64>(limits.maxOutput - output, produced));
        if (room > 0) {
            output += room;
            crc = static_cast<quint32>(crc32(crc, buffer.data(), static_cast<uInt>(room)));
            const Status taken = sink(QByteArrayView(reinterpret_cast<const char *>(buffer.data()), qsizetype(room)));
            if (!taken)
                return taken.error();
        }
        if (room < produced)
            return makeError(ErrorKind::TooLarge, QStringLiteral("gzip: output larger than %1 bytes").arg(limits.maxOutput));
        if (status == Z_NEED_DICT || status == Z_DATA_ERROR || status == Z_STREAM_ERROR || status == Z_MEM_ERROR)
            return malformed(QStringLiteral("gzip: %1").arg(QString::fromLatin1(stream.msg ? stream.msg : "inflate failed")));
        if (status == Z_STREAM_END) {
            phase = Phase::Trailer;
            return piece.size() - qsizetype(stream.avail_in);
        }
        // Z_BUF_ERROR: no progress was possible, which with input left
        // cannot happen and without input means "give me more".
        if (status == Z_BUF_ERROR || (stream.avail_in == 0 && stream.avail_out != 0))
            return piece.size() - qsizetype(stream.avail_in);
    }
}

Status GzipDecoder::State::checkTrailer()
{
    ByteReader reader(pending);
    const auto crcField = reader.u32le();
    const auto sizeField = reader.u32le();
    if (!crcField || !sizeField)
        return malformed(QStringLiteral("gzip: short trailer"));
    if (*crcField != crc)
        return makeError(ErrorKind::Mismatch, QStringLiteral("gzip: CRC-32 of the output is %1, the trailer says %2")
                                                  .arg(crc, 8, 16, QLatin1Char('0'))
                                                  .arg(*crcField, 8, 16, QLatin1Char('0')));
    if (*sizeField != static_cast<quint32>(output & 0xffffffffu))
        return makeError(ErrorKind::Mismatch, QStringLiteral("gzip: output is %1 bytes, the trailer says %2 (mod 2^32)")
                                                  .arg(output)
                                                  .arg(*sizeField));
    pending.clear();
    return {};
}

} // namespace tavern::unity
