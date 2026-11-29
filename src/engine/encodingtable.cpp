// SPDX-License-Identifier: GPL-3.0-or-later
#include "encodingtable.h"

#include <algorithm>

#include "bytereader.h"

namespace tavern {

namespace {

constexpr qsizetype headerSize = 22;
constexpr quint8 supportedVersion = 1;
constexpr quint8 keySize = 16;
// An encoding-key record: the key, a 4-byte ESpec number, a 5-byte size.
constexpr qsizetype encodedRecordSize = keySize + 4 + 5;
// The ESpec number of the end record some tables put after the last
// encoding-key record (the recorded one does: 16 zeros, ff ff ff ff, 5 zeros).
constexpr quint32 endRecordEspec = 0xffffffff;

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("encoding table: ") + message);
}

Error mismatch(const QString &message)
{
    return makeError(ErrorKind::Mismatch, QStringLiteral("encoding table: ") + message);
}

bool allZero(QByteArrayView bytes)
{
    return std::all_of(bytes.begin(), bytes.end(), [](char byte) { return byte == 0; });
}

bool isZeroKey(const Md5 &key)
{
    return std::all_of(key.begin(), key.end(), [](quint8 byte) { return byte == 0; });
}

// One entry of a page index: the first key of the page and the MD5 of the
// whole page, padding included.
struct PageIndexEntry {
    Md5 firstKey{};
    Md5 checksum{};
};

Result<QList<PageIndexEntry>> readPageIndex(ByteReader &reader, quint32 count, QLatin1StringView what)
{
    // The whole index must be there before anything is kept, so a count from
    // a hostile header cannot make a large list.
    auto index = reader.sub(quint64(count) * (keySize + 16));
    if (!index)
        return malformed(QStringLiteral("the %1 page index (%2 pages) runs past the end of the table").arg(what).arg(count));
    QList<PageIndexEntry> entries;
    entries.reserve(qsizetype(count));
    for (quint32 i = 0; i < count; ++i) {
        const auto first = index->array<keySize>();
        const auto checksum = index->array<16>();
        if (!first || !checksum)
            return malformed(QStringLiteral("the %1 page index is cut short").arg(what));
        entries.append(PageIndexEntry{*first, *checksum});
    }
    return entries;
}

// The pages a page index describes, each checked against its MD5.
Result<QList<QByteArrayView>> readPages(ByteReader &reader, const QList<PageIndexEntry> &index, quint32 pageSize,
                                        QLatin1StringView what)
{
    // All pages must be there before any is checked, so a header that
    // places them past the end is reported as that, not as a checksum.
    auto area = reader.sub(quint64(index.size()) * pageSize);
    if (!area)
        return malformed(QStringLiteral("the %1 pages (%2 of %3 bytes) run past the end of the table")
                             .arg(what)
                             .arg(index.size())
                             .arg(pageSize));
    QList<QByteArrayView> pages;
    pages.reserve(index.size());
    for (qsizetype i = 0; i < index.size(); ++i) {
        const auto page = area->bytes(pageSize);
        if (!page)
            return malformed(QStringLiteral("%1 page %2 cannot be read").arg(what).arg(i));
        if (md5Of(*page) != index.at(i).checksum)
            return mismatch(QStringLiteral("%1 page %2 does not match its checksum").arg(what).arg(i));
        pages.append(*page);
    }
    return pages;
}

// Checks the rule every record shares: the first record of a page is the
// key the index names, and every key is above the one before it.
Status checkOrder(const Md5 &key, bool firstOnPage, const PageIndexEntry &page, const std::optional<Md5> &previous,
                  QLatin1StringView what, qsizetype pageNumber)
{
    if (firstOnPage && key != page.firstKey)
        return mismatch(QStringLiteral("%1 page %2 starts with %3, its index says %4")
                            .arg(what)
                            .arg(pageNumber)
                            .arg(toHex(key), toHex(page.firstKey)));
    if (previous && !(*previous < key))
        return malformed(QStringLiteral("%1 page %2: key %3 does not follow %4 in order")
                             .arg(what)
                             .arg(pageNumber)
                             .arg(toHex(key), toHex(*previous)));
    return {};
}

} // namespace

EncodingContent EncodingTable::contentAt(qsizetype index) const
{
    const ContentRecord &record = m_content.at(index);
    return EncodingContent{record.contentKey, record.contentSize,
                           std::span<const Md5>(m_encodingKeys.constData() + record.firstKey, std::size_t(record.keyCount))};
}

std::optional<EncodingContent> EncodingTable::findContent(const Md5 &contentKey) const
{
    const auto found = std::lower_bound(m_content.cbegin(), m_content.cend(), contentKey,
                                        [](const ContentRecord &record, const Md5 &key) { return record.contentKey < key; });
    if (found == m_content.cend() || found->contentKey != contentKey)
        return std::nullopt;
    return contentAt(found - m_content.cbegin());
}

std::optional<EncodingObject> EncodingTable::findEncoded(const Md5 &encodingKey) const
{
    const auto found = std::lower_bound(m_encoded.cbegin(), m_encoded.cend(), encodingKey,
                                        [](const EncodingObject &record, const Md5 &key) { return record.encodingKey < key; });
    if (found == m_encoded.cend() || found->encodingKey != encodingKey)
        return std::nullopt;
    return *found;
}

Result<EncodingTable> parseEncodingTable(QByteArrayView data)
{
    ByteReader reader(data);
    const auto magic = reader.bytes(2);
    const auto version = reader.u8();
    const auto contentKeySize = reader.u8();
    const auto encodingKeySize = reader.u8();
    const auto contentPageKiB = reader.u16be();
    const auto encodedPageKiB = reader.u16be();
    const auto contentPages = reader.u32be();
    const auto encodedPages = reader.u32be();
    const auto flags = reader.u8();
    const auto especSize = reader.u32be();
    if (!magic || !version || !contentKeySize || !encodingKeySize || !contentPageKiB || !encodedPageKiB || !contentPages
        || !encodedPages || !flags || !especSize)
        return malformed(QStringLiteral("the table is shorter than its %1-byte header").arg(headerSize));
    if (*magic != QByteArrayView("EN"))
        return malformed(QStringLiteral("the table does not start with 'EN'"));
    if (*version != supportedVersion)
        return makeError(ErrorKind::Unsupported, QStringLiteral("encoding table: version %1 is not supported (only 1)").arg(*version));
    if (*contentKeySize != keySize || *encodingKeySize != keySize)
        return makeError(ErrorKind::Unsupported, QStringLiteral("encoding table: key lengths %1 and %2 are not supported (only 16)")
                                                     .arg(*contentKeySize)
                                                     .arg(*encodingKeySize));
    if (*flags != 0)
        return makeError(ErrorKind::Unsupported, QStringLiteral("encoding table: flags 0x%1 are not supported").arg(*flags, 2, 16, QLatin1Char('0')));
    if (*contentPageKiB == 0 || *encodedPageKiB == 0)
        return malformed(QStringLiteral("a page size is zero"));

    EncodingTable table;
    table.m_contentPages = *contentPages;
    table.m_encodedPages = *encodedPages;
    table.m_contentPageSize = quint32(*contentPageKiB) * 1024;
    table.m_encodedPageSize = quint32(*encodedPageKiB) * 1024;

    // The ESpec dictionary: zero-terminated strings filling exactly S bytes.
    auto especs = reader.sub(*especSize);
    if (!especs)
        return malformed(QStringLiteral("the ESpec dictionary (%1 bytes) runs past the end of the table").arg(*especSize));
    while (!especs->atEnd()) {
        const auto text = especs->cString();
        if (!text)
            return malformed(QStringLiteral("the last ESpec string is not terminated"));
        table.m_especs.append(QString::fromLatin1(*text));
    }

    // Content-key pages.
    const auto contentIndex = readPageIndex(reader, *contentPages, QLatin1StringView("content-key"));
    if (!contentIndex)
        return contentIndex.error();
    const auto contentPageViews = readPages(reader, *contentIndex, table.m_contentPageSize, QLatin1StringView("content-key"));
    if (!contentPageViews)
        return contentPageViews.error();
    std::optional<Md5> previous;
    for (qsizetype pageNumber = 0; pageNumber < contentPageViews->size(); ++pageNumber) {
        ByteReader page(contentPageViews->at(pageNumber));
        bool first = true;
        while (!page.atEnd()) {
            const auto count = page.u8();
            if (!count)
                return malformed(QStringLiteral("content-key page %1 cannot be read").arg(pageNumber));
            if (*count == 0) {
                if (first)
                    return malformed(QStringLiteral("content-key page %1 holds no record").arg(pageNumber));
                const auto rest = page.bytes(page.remaining());
                if (!rest || !allZero(*rest))
                    return malformed(QStringLiteral("content-key page %1 has non-zero bytes after its last record").arg(pageNumber));
                break;
            }
            const auto size = page.u40be();
            const auto contentKey = page.array<keySize>();
            if (!size || !contentKey)
                return malformed(QStringLiteral("a record of content-key page %1 runs past the end of the page").arg(pageNumber));
            const Status order = checkOrder(*contentKey, first, contentIndex->at(pageNumber), previous,
                                            QLatin1StringView("content-key"), pageNumber);
            if (!order)
                return order.error();
            const qsizetype firstKey = table.m_encodingKeys.size();
            for (quint8 i = 0; i < *count; ++i) {
                const auto encodingKey = page.array<keySize>();
                if (!encodingKey)
                    return malformed(QStringLiteral("a record of content-key page %1 runs past the end of the page").arg(pageNumber));
                table.m_encodingKeys.append(*encodingKey);
            }
            table.m_content.append(EncodingTable::ContentRecord{*contentKey, *size, firstKey, qsizetype(*count)});
            previous = *contentKey;
            first = false;
        }
    }

    // Encoding-key pages.
    const auto encodedIndex = readPageIndex(reader, *encodedPages, QLatin1StringView("encoding-key"));
    if (!encodedIndex)
        return encodedIndex.error();
    const auto encodedPageViews = readPages(reader, *encodedIndex, table.m_encodedPageSize, QLatin1StringView("encoding-key"));
    if (!encodedPageViews)
        return encodedPageViews.error();
    previous.reset();
    for (qsizetype pageNumber = 0; pageNumber < encodedPageViews->size(); ++pageNumber) {
        ByteReader page(encodedPageViews->at(pageNumber));
        bool first = true;
        while (page.remaining() >= encodedRecordSize) {
            const auto encodingKey = page.array<keySize>();
            const auto espec = page.u32be();
            const auto size = page.u40be();
            if (!encodingKey || !espec || !size)
                return malformed(QStringLiteral("encoding-key page %1 cannot be read").arg(pageNumber));
            if (isZeroKey(*encodingKey)) {
                // The end of the page's records: either the explicit end
                // record or plain zero padding.
                if (first)
                    return malformed(QStringLiteral("encoding-key page %1 holds no record").arg(pageNumber));
                if ((*espec != 0 && *espec != endRecordEspec) || *size != 0)
                    return malformed(QStringLiteral("encoding-key page %1 has a zero key with ESpec %2 and size %3")
                                         .arg(pageNumber)
                                         .arg(*espec)
                                         .arg(*size));
                break;
            }
            const Status order = checkOrder(*encodingKey, first, encodedIndex->at(pageNumber), previous,
                                            QLatin1StringView("encoding-key"), pageNumber);
            if (!order)
                return order.error();
            if (*espec >= quint64(table.m_especs.size()))
                return malformed(QStringLiteral("encoding key %1 names ESpec %2, the dictionary has %3")
                                     .arg(toHex(*encodingKey))
                                     .arg(*espec)
                                     .arg(table.m_especs.size()));
            table.m_encoded.append(EncodingObject{*encodingKey, *espec, *size});
            previous = *encodingKey;
            first = false;
        }
        if (first)
            return malformed(QStringLiteral("encoding-key page %1 holds no record").arg(pageNumber));
        const auto rest = page.bytes(page.remaining());
        if (!rest || !allZero(*rest))
            return malformed(QStringLiteral("encoding-key page %1 has non-zero bytes after its last record").arg(pageNumber));
    }

    // Whatever follows the last page is the ESpec the table itself was
    // encoded with.
    const auto tail = reader.bytes(reader.remaining());
    if (!tail)
        return malformed(QStringLiteral("the table's own ESpec cannot be read"));
    table.m_tableEspec = tail->toByteArray();
    return table;
}

} // namespace tavern
