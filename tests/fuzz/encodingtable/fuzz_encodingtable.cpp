// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the encoding table parser (src/engine/encodingtable.h).
//
// Every input is parsed twice:
//
// 1. as it is, which exercises the header and section checks, and the page
//    checksums against random bytes;
// 2. re-checksummed: where the header's sections lie inside the input, the
//    harness writes each page's real MD5 into its index entry, so mutated
//    page contents get past the checksums into the record parsing (first
//    keys, key order, padding, records crossing a page, ESpec numbers),
//    which random bytes could never reach against an MD5.
//
// A table that parses must keep what the parser promises: keys rising
// strictly in both key orders, every content with at least one encoding key,
// every ESpec number inside the dictionary, and every record found again by
// its own key. A broken promise traps like a crash does.
//
// The seeds are small tables cut from the BLTE-decoded encoding tables of
// the synthetic builds and of any recording, and the synthetic tables whole
// (tools/make_fuzz_seeds.py; bin/fuzz writes them). By hand:
//   build/check/fuzz/tests/fuzz/encodingtable/fuzz_encodingtable -max_total_time=60 \
//       build/fuzz-corpus/encodingtable build/check/fuzz-seeds/encodingtable

#include <QByteArray>

#include <cstdint>
#include <cstdio>

#include "encodingtable.h"
#include "md5.h"

using namespace tavern;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_encodingtable: check failed at line %d: %s\n", __LINE__, #condition);     \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

quint64 readBe(const QByteArray &data, qsizetype at, int width)
{
    quint64 value = 0;
    for (int i = 0; i < width; ++i)
        value = (value << 8) | static_cast<quint8>(data.at(at + i));
    return value;
}

void checkTable(const Result<EncodingTable> &table)
{
    if (!table)
        return;
    std::optional<Md5> previous;
    for (qsizetype i = 0; i < table->contentCount(); ++i) {
        const EncodingContent content = table->contentAt(i);
        CHECK(!previous || *previous < content.contentKey);
        previous = content.contentKey;
        CHECK(!content.encodingKeys.empty());
        const auto found = table->findContent(content.contentKey);
        CHECK(found && found->contentKey == content.contentKey && found->contentSize == content.contentSize);
        CHECK(found->encodingKeys.size() == content.encodingKeys.size());
        CHECK(content.contentSize < (quint64(1) << 40));
    }
    previous.reset();
    for (const EncodingObject &object : table->encodedObjects()) {
        CHECK(!previous || *previous < object.encodingKey);
        previous = object.encodingKey;
        CHECK(object.especIndex < quint64(table->especs().size()));
        const auto found = table->findEncoded(object.encodingKey);
        CHECK(found && found->encodedSize == object.encodedSize && found->especIndex == object.especIndex);
    }
    CHECK(table->contentPageSize() > 0 && table->encodedPageSize() > 0);
}

// Writes the real MD5 of every page into its index entry, for both page
// tables, as far as the header's layout fits inside the input. Returns false
// when it does not fit at all.
bool rechecksum(QByteArray &data)
{
    if (data.size() < 22)
        return false;
    const qsizetype contentPage = qsizetype(readBe(data, 5, 2)) * 1024;
    const qsizetype encodedPage = qsizetype(readBe(data, 7, 2)) * 1024;
    const quint64 contentPages = readBe(data, 9, 4);
    const quint64 encodedPages = readBe(data, 13, 4);
    const quint64 especSize = readBe(data, 18, 4);
    if (contentPage == 0 || encodedPage == 0)
        return false;
    quint64 at = 22 + especSize;
    const auto fix = [&data, &at](quint64 pages, qsizetype pageSize) {
        const quint64 indexStart = at;
        const quint64 size = quint64(data.size());
        if (pages > size / 32 || indexStart > size || pages * 32 > size - indexStart)
            return false;
        const quint64 pagesStart = indexStart + pages * 32;
        if (pages > size / quint64(pageSize) || pagesStart > size || pages * quint64(pageSize) > size - pagesStart)
            return false;
        for (quint64 i = 0; i < pages; ++i) {
            const Md5 sum = md5Of(QByteArrayView(data).sliced(qsizetype(pagesStart + i * quint64(pageSize)), pageSize));
            for (int b = 0; b < 16; ++b)
                data[qsizetype(indexStart + i * 32 + 16 + quint64(b))] = static_cast<char>(sum[std::size_t(b)]);
        }
        at = pagesStart + pages * quint64(pageSize);
        return true;
    };
    return fix(contentPages, contentPage) && fix(encodedPages, encodedPage);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    QByteArray input(reinterpret_cast<const char *>(data), qsizetype(size));
    checkTable(parseEncodingTable(input));
    if (rechecksum(input))
        checkTable(parseEncodingTable(input));
    return 0;
}
