// SPDX-License-Identifier: GPL-3.0-or-later
#include "xar.h"

#include <QCryptographicHash>
#include <QScopeGuard>
#include <QXmlStreamReader>

#include <zlib.h>

#include "bytereader.h"

namespace tavern::unity {

namespace {

constexpr quint32 xarMagic = 0x78617221; // "xar!"
constexpr quint32 checksumSha1 = 1;
constexpr int sha1Bytes = 20;

Error malformed(const QString &message) { return makeError(ErrorKind::Malformed, message); }

// Leaf values of the TOC are short; one that is not is not a TOC.
constexpr qsizetype maxLeafText = 4096;

bool isDecimal(QStringView text)
{
    if (text.isEmpty() || text.size() > 20)
        return false;
    for (const QChar c : text)
        if (c < u'0' || c > u'9')
            return false;
    return true;
}

bool isHex(QStringView text)
{
    for (const QChar c : text) {
        const char16_t u = c.unicode();
        if (!((u >= u'0' && u <= u'9') || (u >= u'a' && u <= u'f') || (u >= u'A' && u <= u'F')))
            return false;
    }
    return true;
}

// The digest length a checksum style must have, 0 if the style is unknown
// (then any even number of hex digits up to 128 is taken as it is).
int digestBytes(QStringView style)
{
    if (style == u"sha1")
        return sha1Bytes;
    if (style == u"md5")
        return 16;
    if (style == u"sha256")
        return 32;
    if (style == u"sha512")
        return 64;
    return 0;
}

class TocParser {
public:
    TocParser(QByteArrayView xml, const XarLimits &limits) : m_xml(xml.toByteArray()), m_limits(limits) {}

    Result<XarToc> run()
    {
        const Status parsed = document();
        if (!parsed)
            return parsed.error().within(QStringLiteral("xar TOC"));
        if (m_xml.hasError())
            return xmlError();
        const Status paths = buildPaths();
        if (!paths)
            return paths.error().within(QStringLiteral("xar TOC"));
        return std::move(m_toc);
    }

private:
    Error xmlError() const
    {
        return malformed(QStringLiteral("xar TOC: XML error at line %1: %2").arg(m_xml.lineNumber()).arg(m_xml.errorString()));
    }

    Status document()
    {
        // Up to the root element only the prolog may appear; a DTD is
        // refused so no entity can be declared, let alone expanded.
        while (!m_xml.atEnd()) {
            const auto token = m_xml.readNext();
            if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference)
                return malformed(QStringLiteral("has a DTD or an entity reference"));
            if (token == QXmlStreamReader::StartElement)
                break;
        }
        if (m_xml.hasError())
            return xmlError();
        if (m_xml.tokenType() != QXmlStreamReader::StartElement || m_xml.name() != u"xar")
            return malformed(QStringLiteral("the root element is not <xar>"));
        bool sawToc = false;
        while (m_xml.readNextStartElement()) {
            if (m_xml.name() == u"toc") {
                if (sawToc)
                    return malformed(QStringLiteral("more than one <toc>"));
                sawToc = true;
                const Status toc = parseToc();
                if (!toc)
                    return toc;
            } else {
                m_xml.skipCurrentElement();
            }
        }
        if (m_xml.hasError())
            return xmlError();
        if (!sawToc)
            return malformed(QStringLiteral("no <toc>"));
        // Nothing but whitespace, comments and processing instructions may
        // follow the root element (the XML reader enforces it while reading
        // to the end).
        while (!m_xml.atEnd()) {
            const auto token = m_xml.readNext();
            if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference)
                return malformed(QStringLiteral("has a DTD or an entity reference"));
        }
        if (m_xml.hasError())
            return xmlError();
        return {};
    }

    Status parseToc()
    {
        bool sawChecksum = false;
        while (m_xml.readNextStartElement()) {
            if (m_xml.name() == u"checksum") {
                if (sawChecksum)
                    return malformed(QStringLiteral("more than one TOC <checksum>"));
                sawChecksum = true;
                m_toc.checksumStyle = m_xml.attributes().value(QLatin1String("style")).toString();
                std::optional<quint64> offset, size;
                while (m_xml.readNextStartElement()) {
                    if (m_xml.name() == u"offset") {
                        if (offset)
                            return malformed(QStringLiteral("TOC <checksum> has two <offset>"));
                        auto value = number();
                        if (!value)
                            return value.error();
                        offset = *value;
                    } else if (m_xml.name() == u"size") {
                        if (size)
                            return malformed(QStringLiteral("TOC <checksum> has two <size>"));
                        auto value = number();
                        if (!value)
                            return value.error();
                        size = *value;
                    } else {
                        m_xml.skipCurrentElement();
                    }
                }
                if (!offset || !size)
                    return malformed(QStringLiteral("TOC <checksum> lacks <offset> or <size>"));
                m_toc.checksumOffset = *offset;
                m_toc.checksumSize = *size;
            } else if (m_xml.name() == u"file") {
                const Status file = parseFile(-1, 1);
                if (!file)
                    return file;
            } else {
                // <creation-time>, <signature>, <x-signature>: not needed,
                // the package is checked by the MD5 Unity's API gives
                // (doc-5 F2) and by the SHA-1 sums of the TOC.
                m_xml.skipCurrentElement();
            }
            if (m_xml.hasError())
                return xmlError();
        }
        if (m_xml.hasError())
            return xmlError();
        if (!sawChecksum)
            return malformed(QStringLiteral("no TOC <checksum>"));
        return {};
    }

    Status parseFile(int parent, int depth)
    {
        if (depth > m_limits.maxDepth)
            return makeError(ErrorKind::TooLarge, QStringLiteral("<file> elements nested deeper than %1").arg(m_limits.maxDepth));
        if (int(m_toc.files.size()) >= m_limits.maxFiles)
            return makeError(ErrorKind::TooLarge, QStringLiteral("more than %1 <file> elements").arg(m_limits.maxFiles));
        const int index = int(m_toc.files.size());
        m_toc.files.push_back(XarFile{});
        m_toc.files.back().parent = parent;
        m_names.push_back({});
        while (m_xml.readNextStartElement()) {
            if (m_xml.name() == u"file") {
                const Status child = parseFile(index, depth + 1);
                if (!child)
                    return child;
                continue;
            }
            // m_toc.files may have grown in the recursion above; index it
            // afresh each time instead of keeping a reference.
            if (m_xml.name() == u"name") {
                auto name = leafText();
                if (!name)
                    return name.error();
                const Status valid = checkName(*name);
                if (!valid)
                    return valid;
                if (!m_names[std::size_t(index)].isEmpty() && m_names[std::size_t(index)] != *name)
                    return malformed(QStringLiteral("<file> has two different names, '%1' and '%2'")
                                         .arg(m_names[std::size_t(index)], *name));
                m_names[std::size_t(index)] = *name;
            } else if (m_xml.name() == u"type") {
                auto type = leafText();
                if (!type)
                    return type.error();
                if (!m_toc.files[std::size_t(index)].type.isEmpty())
                    return malformed(QStringLiteral("<file> has two <type> elements"));
                m_toc.files[std::size_t(index)].type = *type;
            } else if (m_xml.name() == u"data") {
                if (m_toc.files[std::size_t(index)].data)
                    return malformed(QStringLiteral("<file> has two <data> elements"));
                auto data = parseData();
                if (!data)
                    return data.error();
                m_toc.files[std::size_t(index)].data = std::move(*data);
            } else {
                // <mode>, <uid>, <ea>, times: the installer takes the modes
                // from the cpio payload, not from the container.
                m_xml.skipCurrentElement();
            }
            if (m_xml.hasError())
                return xmlError();
        }
        if (m_xml.hasError())
            return xmlError();
        if (m_names[std::size_t(index)].isEmpty())
            return malformed(QStringLiteral("a <file> without <name>"));
        return {};
    }

    Result<XarData> parseData()
    {
        XarData data;
        std::optional<quint64> offset, length, size;
        bool sawEncoding = false;
        while (m_xml.readNextStartElement()) {
            const auto name = m_xml.name();
            std::optional<quint64> *field = name == u"offset" ? &offset
                : name == u"length"                           ? &length
                : name == u"size"                             ? &size
                                                              : nullptr;
            if (field) {
                if (*field)
                    return malformed(QStringLiteral("<data> has two <%1>").arg(name.toString()));
                auto value = number();
                if (!value)
                    return value.error();
                *field = *value;
            } else if (name == u"encoding") {
                if (sawEncoding)
                    return malformed(QStringLiteral("<data> has two <encoding>"));
                sawEncoding = true;
                data.encoding = m_xml.attributes().value(QLatin1String("style")).toString();
                m_xml.skipCurrentElement();
            } else if (name == u"archived-checksum" || name == u"extracted-checksum") {
                const bool archived = name == u"archived-checksum";
                std::optional<XarChecksum> &target = archived ? data.archived : data.extracted;
                if (target)
                    return malformed(QStringLiteral("<data> has two <%1>").arg(name.toString()));
                const QString style = m_xml.attributes().value(QLatin1String("style")).toString();
                auto hex = leafText();
                if (!hex)
                    return hex.error();
                const QString digits = hex->trimmed();
                const int expected = digestBytes(style);
                if (!isHex(digits) || digits.isEmpty() || digits.size() % 2 != 0 || digits.size() > 128
                    || (expected != 0 && digits.size() != 2 * expected))
                    return malformed(QStringLiteral("checksum '%1' is not a %2 digest").arg(digits, style));
                target = XarChecksum{style, QByteArray::fromHex(digits.toLatin1())};
            } else {
                m_xml.skipCurrentElement();
            }
            if (m_xml.hasError())
                return xmlError();
        }
        if (m_xml.hasError())
            return xmlError();
        if (!offset || !length || !size || !sawEncoding)
            return malformed(QStringLiteral("<data> lacks <offset>, <length>, <size> or <encoding>"));
        data.offset = *offset;
        data.length = *length;
        data.size = *size;
        return data;
    }

    // The text of an element with no child elements.
    Result<QString> leafText()
    {
        const QString text = m_xml.readElementText(QXmlStreamReader::ErrorOnUnexpectedElement);
        if (m_xml.hasError())
            return xmlError();
        if (text.size() > maxLeafText)
            return makeError(ErrorKind::TooLarge, QStringLiteral("an element's text is longer than %1 characters").arg(maxLeafText));
        return text;
    }

    Result<quint64> number()
    {
        auto text = leafText();
        if (!text)
            return text.error();
        const QString digits = text->trimmed();
        bool ok = false;
        const quint64 value = digits.toULongLong(&ok, 10);
        if (!isDecimal(digits) || !ok)
            return malformed(QStringLiteral("'%1' is not a decimal number").arg(digits.left(40)));
        return value;
    }

    Status checkName(const QString &name) const
    {
        if (name.isEmpty() || name == u"." || name == u".." || name.contains(u'/') || name.contains(QChar(0)))
            return malformed(QStringLiteral("unusable file name '%1'").arg(name.left(80)));
        if (name.toUtf8().size() > m_limits.maxNameBytes)
            return makeError(ErrorKind::TooLarge, QStringLiteral("a file name longer than %1 bytes").arg(m_limits.maxNameBytes));
        return {};
    }

    // Parents always come before their children in the list, so one pass in
    // order finds every parent's path ready.
    Status buildPaths()
    {
        for (std::size_t i = 0; i < m_toc.files.size(); ++i) {
            XarFile &file = m_toc.files[i];
            file.path = file.parent < 0 ? m_names[i]
                                        : m_toc.files[std::size_t(file.parent)].path + QLatin1Char('/') + m_names[i];
        }
        return {};
    }

    QXmlStreamReader m_xml;
    const XarLimits &m_limits;
    XarToc m_toc;
    std::vector<QString> m_names;
};

} // namespace

Result<XarHeader> parseXarHeader(QByteArrayView head, const XarLimits &limits)
{
    ByteReader reader(head);
    const auto magic = reader.u32be();
    const auto size = reader.u16be();
    const auto version = reader.u16be();
    const auto compressed = reader.u64be();
    const auto uncompressed = reader.u64be();
    const auto algorithm = reader.u32be();
    if (!magic || !size || !version || !compressed || !uncompressed || !algorithm)
        return malformed(QStringLiteral("xar: shorter than the 28-byte header (%1 bytes)").arg(head.size()));
    if (*magic != xarMagic)
        return malformed(QStringLiteral("xar: no 'xar!' magic (0x%1)").arg(*magic, 8, 16, QLatin1Char('0')));
    if (*size < xarMinHeaderSize)
        return malformed(QStringLiteral("xar: header size %1 is below 28").arg(*size));
    if (*version != 1)
        return makeError(ErrorKind::Unsupported, QStringLiteral("xar: version %1, only 1 is known").arg(*version));
    if (*algorithm != checksumSha1)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("xar: TOC checksum algorithm %1, only SHA-1 (1) is implemented").arg(*algorithm));
    if (*compressed == 0 || *uncompressed == 0)
        return malformed(QStringLiteral("xar: empty table of contents"));
    if (*compressed > limits.maxCompressedToc || *uncompressed > limits.maxUncompressedToc)
        return makeError(ErrorKind::TooLarge, QStringLiteral("xar: TOC of %1 compressed / %2 bytes is over the limit")
                                                  .arg(*compressed)
                                                  .arg(*uncompressed));
    return XarHeader{*size, *version, *compressed, *uncompressed, *algorithm};
}

Result<QByteArray> inflateXarToc(QByteArrayView compressed, const XarHeader &header, const XarLimits &limits)
{
    if (header.tocUncompressed > limits.maxUncompressedToc || header.tocCompressed > limits.maxCompressedToc)
        return makeError(ErrorKind::TooLarge, QStringLiteral("xar: TOC over the limit"));
    if (quint64(compressed.size()) != header.tocCompressed)
        return malformed(QStringLiteral("xar: %1 bytes of TOC given, the header says %2")
                             .arg(compressed.size())
                             .arg(header.tocCompressed));
    QByteArray output(qsizetype(header.tocUncompressed), Qt::Uninitialized);
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK)
        return makeError(ErrorKind::Malformed, QStringLiteral("xar: zlib could not start"));
    const auto end = qScopeGuard([&stream] { inflateEnd(&stream); });
    // Both sizes are capped far below 4 GiB above, so they fit zlib's uInt.
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.data()));
    stream.avail_in = static_cast<uInt>(compressed.size());
    stream.next_out = reinterpret_cast<Bytef *>(output.data());
    stream.avail_out = static_cast<uInt>(output.size());
    // One call with room for the whole declared output: a stream that needs
    // more is longer than the header says.
    const int status = inflate(&stream, Z_FINISH);
    if (status != Z_STREAM_END) {
        if (status == Z_BUF_ERROR && stream.avail_out == 0)
            return malformed(QStringLiteral("xar: TOC inflates to more than the %1 bytes the header says").arg(header.tocUncompressed));
        return malformed(QStringLiteral("xar: TOC is not a complete zlib stream (%1)")
                             .arg(QString::fromLatin1(stream.msg ? stream.msg : "truncated")));
    }
    if (stream.avail_out != 0)
        return malformed(QStringLiteral("xar: TOC inflates to %1 bytes, the header says %2")
                             .arg(stream.total_out)
                             .arg(header.tocUncompressed));
    if (stream.avail_in != 0)
        return malformed(QStringLiteral("xar: %1 bytes after the end of the TOC's zlib stream").arg(stream.avail_in));
    return output;
}

Result<XarToc> parseXarToc(QByteArrayView xml, const XarLimits &limits)
{
    if (quint64(xml.size()) > limits.maxUncompressedToc)
        return makeError(ErrorKind::TooLarge, QStringLiteral("xar TOC: %1 bytes is over the limit").arg(xml.size()));
    return TocParser(xml, limits).run();
}

Status checkXarTocChecksum(const XarToc &toc, QByteArrayView compressedToc, QByteArrayView digest)
{
    if (toc.checksumStyle != u"sha1" || toc.checksumSize != sha1Bytes)
        return makeError(ErrorKind::Unsupported, QStringLiteral("xar: TOC checksum '%1' of %2 bytes, expected sha1 of 20")
                                                     .arg(toc.checksumStyle)
                                                     .arg(toc.checksumSize));
    if (digest.size() != sha1Bytes)
        return malformed(QStringLiteral("xar: the TOC checksum lies outside the file"));
    const QByteArray actual = QCryptographicHash::hash(compressedToc, QCryptographicHash::Sha1);
    if (actual != digest)
        return makeError(ErrorKind::Mismatch, QStringLiteral("xar: TOC SHA-1 is %1, the heap says %2")
                                                  .arg(QString::fromLatin1(actual.toHex()),
                                                       QString::fromLatin1(digest.toByteArray().toHex())));
    return {};
}

Result<XarFile> findComponentPayload(const XarToc &toc)
{
    std::optional<XarFile> found;
    int count = 0;
    for (const XarFile &file : toc.files) {
        if (file.parent < 0 || !file.path.endsWith(QLatin1String("/Payload")))
            continue;
        const XarFile &parent = toc.files[std::size_t(file.parent)];
        if (parent.parent != -1 || parent.type != u"directory")
            continue;
        ++count;
        found = file;
    }
    if (count == 0)
        return makeError(ErrorKind::NotFound, QStringLiteral("xar: no <package>/Payload in the archive"));
    if (count > 1)
        return makeError(ErrorKind::Ambiguous, QStringLiteral("xar: %1 component packages carry a Payload").arg(count));
    if (found->type != u"file" || !found->data)
        return malformed(QStringLiteral("xar: %1 is a %2 without data").arg(found->path, found->type));
    return *found;
}

Result<XarArchive> parseXarArchive(QByteArrayView file, const XarLimits &limits)
{
    auto header = parseXarHeader(file, limits);
    if (!header)
        return header.error();
    ByteReader reader(file);
    auto compressed = reader.slice(header->headerSize, header->tocCompressed);
    if (!compressed)
        return malformed(QStringLiteral("xar: the file ends inside the TOC"));
    const auto compressedBytes = compressed->bytes(compressed->size());
    if (!compressedBytes)
        return malformed(QStringLiteral("xar: the file ends inside the TOC"));
    auto xml = inflateXarToc(*compressedBytes, *header, limits);
    if (!xml)
        return xml.error();
    auto toc = parseXarToc(*xml, limits);
    if (!toc)
        return toc.error();
    const quint64 heap = quint64(header->headerSize) + header->tocCompressed;
    // heap and the checksum offset are both bounded by the file size before
    // they are added (slice refuses either one alone if it is too large).
    if (heap > quint64(file.size()) || toc->checksumOffset > quint64(file.size()))
        return malformed(QStringLiteral("xar: the TOC checksum lies outside the file"));
    auto digest = reader.slice(heap + toc->checksumOffset, std::min<quint64>(toc->checksumSize, sha1Bytes));
    if (!digest)
        return malformed(QStringLiteral("xar: the TOC checksum lies outside the file"));
    const auto digestBytes = digest->bytes(digest->size());
    if (!digestBytes)
        return malformed(QStringLiteral("xar: the TOC checksum lies outside the file"));
    const Status checked = checkXarTocChecksum(*toc, *compressedBytes, *digestBytes);
    if (!checked)
        return checked.error();
    return XarArchive{*header, std::move(*toc), heap};
}

} // namespace tavern::unity
