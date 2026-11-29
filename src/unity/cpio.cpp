// SPDX-License-Identifier: GPL-3.0-or-later
#include "cpio.h"

#include <QList>
#include <QStringDecoder>
#include <QStringView>

#include "bytereader.h"

namespace tavern::unity {

namespace {

constexpr char trailerName[] = "TRAILER!!!";

Error malformed(const QString &message) { return makeError(ErrorKind::Malformed, message); }

// An octal field of exactly `width` digits; spaces or signs are refused, as
// the format pads with zeros.
std::optional<quint64> octal(ByteReader &reader, int width)
{
    const auto field = reader.bytes(width);
    if (!field)
        return std::nullopt;
    quint64 value = 0;
    for (const char c : *field) {
        if (c < '0' || c > '7')
            return std::nullopt;
        value = value * 8 + quint64(c - '0');
    }
    return value;
}

} // namespace

Result<QString> normaliseCpioName(QByteArrayView stored)
{
    if (stored.contains('\0'))
        return malformed(QStringLiteral("cpio: a name holds a zero byte"));
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    QString name = decoder(stored);
    if (decoder.hasError())
        return malformed(QStringLiteral("cpio: a name is not UTF-8"));
    if (name.startsWith(u'/'))
        return malformed(QStringLiteral("cpio: absolute name '%1'").arg(name.left(120)));
    if (name == u".")
        return QString();
    if (name.startsWith(QLatin1String("./")))
        name.remove(0, 2);
    for (const QStringView part : QStringView(name).split(u'/')) {
        if (part.isEmpty() || part == u"." || part == u"..")
            return malformed(QStringLiteral("cpio: unsafe name '%1'").arg(name.left(120)));
    }
    return name;
}

CpioReader::CpioReader(CpioLimits limits) : m_limits(limits) {}

Status CpioReader::feed(QByteArrayView input, CpioSink &sink)
{
    if (m_failure)
        return *m_failure;
    Status status = step(input, sink);
    if (!status)
        m_failure = status.error();
    return status;
}

Status CpioReader::finish()
{
    if (m_failure)
        return *m_failure;
    if (m_phase != Phase::Padding)
        m_failure = malformed(QStringLiteral("cpio: the archive ends before its trailer (%1 entries read)").arg(m_entries));
    return m_failure ? Status(*m_failure) : Status();
}

Status CpioReader::step(QByteArrayView input, CpioSink &sink)
{
    ByteReader in(input);
    while (!in.atEnd()) {
        switch (m_phase) {
        case Phase::Header: {
            const auto bytes = in.bytes(std::min(in.remaining(), cpioOdcHeaderSize - m_pending.size()));
            if (!bytes)
                return malformed(QStringLiteral("cpio: input view broke"));
            m_pending.append(*bytes);
            if (m_pending.size() == cpioOdcHeaderSize) {
                const Status header = parseHeader();
                if (!header)
                    return header;
            }
            break;
        }
        case Phase::Name: {
            const auto bytes = in.bytes(std::min(in.remaining(), m_nameSize - m_pending.size()));
            if (!bytes)
                return malformed(QStringLiteral("cpio: input view broke"));
            m_pending.append(*bytes);
            if (m_pending.size() == m_nameSize) {
                const Status name = parseName(sink);
                if (!name)
                    return name;
            }
            break;
        }
        case Phase::Data: {
            const qsizetype length = std::in_range<qsizetype>(m_dataLeft) ? std::min(in.remaining(), qsizetype(m_dataLeft))
                                                                         : in.remaining();
            const auto bytes = in.bytes(length);
            if (!bytes)
                return malformed(QStringLiteral("cpio: input view broke"));
            m_dataLeft -= quint64(length);
            if (m_wanted) {
                const Status taken = sink.data(*bytes);
                if (!taken)
                    return taken;
            }
            if (m_dataLeft == 0) {
                if (m_wanted) {
                    const Status ended = sink.end();
                    if (!ended)
                        return ended;
                }
                m_phase = Phase::Header;
            }
            break;
        }
        case Phase::Padding: {
            const auto bytes = in.bytes(in.remaining());
            if (!bytes)
                return malformed(QStringLiteral("cpio: input view broke"));
            for (const char c : *bytes)
                if (c != 0)
                    return malformed(QStringLiteral("cpio: data after the trailer"));
            if (bytes->size() > m_limits.maxTrailingPadding - m_padding)
                return makeError(ErrorKind::TooLarge, QStringLiteral("cpio: more than %1 bytes of padding after the trailer")
                                                          .arg(m_limits.maxTrailingPadding));
            m_padding += bytes->size();
            break;
        }
        }
    }
    return {};
}

Status CpioReader::parseHeader()
{
    ByteReader reader(m_pending);
    const auto magic = reader.bytes(6);
    if (!magic)
        return malformed(QStringLiteral("cpio: short header"));
    if (*magic != QByteArrayView("070707")) {
        const QByteArray head = magic->toByteArray();
        if (head == "070701" || head == "070702")
            return makeError(ErrorKind::Unsupported, QStringLiteral("cpio: 'newc' archive (magic %1), only odc (070707) is implemented")
                                                         .arg(QString::fromLatin1(head)));
        if ((quint8(head.at(0)) == 0xc7 && quint8(head.at(1)) == 0x71) || (quint8(head.at(0)) == 0x71 && quint8(head.at(1)) == 0xc7))
            return makeError(ErrorKind::Unsupported, QStringLiteral("cpio: old binary archive, only odc (070707) is implemented"));
        return malformed(QStringLiteral("cpio: no odc magic at entry %1 (bytes %2)")
                             .arg(m_entries)
                             .arg(QString::fromLatin1(head.toHex())));
    }
    const auto dev = octal(reader, 6);
    const auto ino = octal(reader, 6);
    const auto mode = octal(reader, 6);
    const auto uid = octal(reader, 6);
    const auto gid = octal(reader, 6);
    const auto nlink = octal(reader, 6);
    const auto rdev = octal(reader, 6);
    const auto mtime = octal(reader, 11);
    const auto nameSize = octal(reader, 6);
    const auto fileSize = octal(reader, 11);
    if (!dev || !ino || !mode || !uid || !gid || !nlink || !rdev || !mtime || !nameSize || !fileSize)
        return malformed(QStringLiteral("cpio: a header field of entry %1 is not octal").arg(m_entries));
    if (m_entries >= m_limits.maxEntries)
        return makeError(ErrorKind::TooLarge, QStringLiteral("cpio: more than %1 entries").arg(m_limits.maxEntries));
    // At least one character and the zero.
    if (*nameSize < 2)
        return malformed(QStringLiteral("cpio: entry %1 has an empty name").arg(m_entries));
    if (*nameSize > quint64(m_limits.maxNameBytes) + 1)
        return makeError(ErrorKind::TooLarge, QStringLiteral("cpio: a name of %1 bytes, the limit is %2")
                                                  .arg(*nameSize - 1)
                                                  .arg(m_limits.maxNameBytes));
    if (*fileSize > m_limits.maxTotalData - m_totalData)
        return makeError(ErrorKind::TooLarge, QStringLiteral("cpio: more than %1 bytes of data").arg(m_limits.maxTotalData));
    m_totalData += *fileSize;
    // Six octal digits hold at most 0777777, which fits the 32-bit fields.
    m_entry = CpioEntry{QString(), quint32(*mode), quint32(*nlink), *fileSize};
    m_nameSize = qsizetype(*nameSize);
    m_pending.clear();
    m_phase = Phase::Name;
    return {};
}

Status CpioReader::parseName(CpioSink &sink)
{
    ByteReader reader(m_pending);
    const auto stored = reader.bytes(m_nameSize - 1);
    const auto zero = reader.u8();
    if (!stored || !zero || *zero != 0)
        return malformed(QStringLiteral("cpio: the name of entry %1 is not zero-terminated").arg(m_entries));
    if (*stored == QByteArrayView(trailerName)) {
        if (m_entry.size != 0)
            return malformed(QStringLiteral("cpio: the trailer carries data"));
        m_pending.clear();
        m_phase = Phase::Padding;
        return {};
    }
    auto name = normaliseCpioName(*stored);
    if (!name)
        return name.error();
    m_entry.name = std::move(*name);
    m_pending.clear();
    ++m_entries;
    auto wanted = sink.begin(m_entry);
    if (!wanted)
        return wanted.error();
    m_wanted = *wanted;
    m_dataLeft = m_entry.size;
    if (m_dataLeft == 0) {
        if (m_wanted) {
            const Status ended = sink.end();
            if (!ended)
                return ended;
        }
        m_phase = Phase::Header;
    } else {
        m_phase = Phase::Data;
    }
    return {};
}

} // namespace tavern::unity
