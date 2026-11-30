// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the two parsers of the CDN's block indexes
// (src/engine/blockindex.h): an archive's index (archiveindex.h) and the
// loose-object index (fileindex.h), which differ only in the footer's offset
// width (zero for the loose one). Every input goes to both; at most one
// accepts it.
//
// Every input is parsed twice, each time under the name it would have (the
// MD5 of its last 28 bytes), so the name check never stops it:
//
// 1. as it is: the footer's checksum and the TOC and block checksums against
//    random bytes;
// 2. re-checksummed: where the footer's layout fits the input, the harness
//    recomputes every block hash in the TOC, the TOC hash and the footer's
//    own checksum, so mutated entries, padding, field widths and counts get
//    past every truncated MD5 into the entry checks.
//
// An index that parses must keep what the parser promises: keys rising
// strictly, every size above zero, offset + size inside 64 bits, the block
// counts adding up to the footer's count, and every entry found again by
// its key. A broken promise traps like a crash does.
//
// A loose-object index that parses must keep the same promises without the
// offset: keys rising strictly, every size above zero, the block counts
// adding up to the footer's count, every entry found again by its key.
//
// The seeds are the recorded indexes of the synthetic builds and of any
// recording, and small loose-object indexes, written by
// tools/make_fuzz_seeds.py (bin/fuzz writes them). By hand:
//   build/check/fuzz/tests/fuzz/archiveindex/fuzz_archiveindex -max_total_time=60 \
//       build/fuzz-corpus/archiveindex build/check/fuzz-seeds/archiveindex

#include <QByteArray>

#include <cstdint>
#include <cstdio>
#include <limits>

#include "archiveindex.h"
#include "fileindex.h"
#include "md5.h"

using namespace tavern;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_archiveindex: check failed at line %d: %s\n", __LINE__, #condition);      \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

void checkIndex(const Result<ArchiveIndex> &index)
{
    if (!index)
        return;
    std::optional<Md5> previous;
    for (const ArchiveIndexEntry &entry : index->entries()) {
        CHECK(!previous || *previous < entry.encodingKey);
        previous = entry.encodingKey;
        CHECK(entry.size > 0);
        CHECK(entry.offset <= std::numeric_limits<quint64>::max() - entry.size);
        const auto found = index->find(entry.encodingKey);
        CHECK(found && found->size == entry.size && found->offset == entry.offset);
    }
    qsizetype total = 0;
    for (const qsizetype count : index->blockEntryCounts()) {
        CHECK(count > 0);
        total += count;
    }
    CHECK(total == index->entries().size());
    CHECK(quint64(total) == index->footer().entryCount);
}

void checkLooseIndex(const Result<FileIndex> &index)
{
    if (!index)
        return;
    CHECK(index->footer().offsetBytes == 0);
    std::optional<Md5> previous;
    for (const FileIndexEntry &entry : index->entries()) {
        CHECK(!previous || *previous < entry.encodingKey);
        previous = entry.encodingKey;
        CHECK(entry.size > 0);
        const auto found = index->find(entry.encodingKey);
        CHECK(found && found->size == entry.size);
    }
    qsizetype total = 0;
    for (const qsizetype count : index->blockEntryCounts()) {
        CHECK(count > 0);
        total += count;
    }
    CHECK(total == index->entries().size());
    CHECK(quint64(total) == index->footer().entryCount);
}

Md5 ownName(const QByteArray &data)
{
    return data.size() >= archiveIndexFooterSize ? md5Of(QByteArrayView(data).last(archiveIndexFooterSize)) : Md5{};
}

// Both kinds; never both accepted.
void parseUnderOwnName(const QByteArray &data)
{
    const auto archive = parseArchiveIndex(data, ownName(data));
    const auto loose = parseFileIndex(data, ownName(data));
    CHECK(!(archive.ok() && loose.ok()));
    checkIndex(archive);
    checkLooseIndex(loose);
}

void writeShortHash(QByteArray &data, qsizetype at, QByteArrayView of)
{
    const Md5 sum = md5Of(of);
    for (int i = 0; i < 8; ++i)
        data[at + i] = static_cast<char>(sum[std::size_t(i)]);
}

// Recomputes the block hashes, the TOC hash and the footer checksum for the
// layout the footer describes. Returns false when that layout does not fit.
bool rechecksum(QByteArray &data)
{
    const qsizetype size = data.size();
    if (size < archiveIndexFooterSize)
        return false;
    const qsizetype footer = size - archiveIndexFooterSize;
    const qsizetype blockSize = qsizetype(static_cast<quint8>(data.at(footer + 11))) * 1024;
    // The TOC entries are always 16 + 8 bytes in the profile; other widths
    // are refused before the blocks are read anyway.
    const qsizetype perBlock = blockSize + 16 + 8;
    if (blockSize == 0 || footer % perBlock != 0)
        return false;
    const qsizetype blocks = footer / perBlock;
    const qsizetype toc = blocks * blockSize;
    for (qsizetype i = 0; i < blocks; ++i)
        writeShortHash(data, toc + blocks * 16 + i * 8, QByteArrayView(data).sliced(i * blockSize, blockSize));
    writeShortHash(data, footer, QByteArrayView(data).sliced(toc, blocks * 24));
    QByteArray checked = data.sliced(footer + 8, 12);
    checked.append(QByteArray(8, '\0'));
    writeShortHash(data, footer + 20, checked);
    return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    QByteArray input(reinterpret_cast<const char *>(data), qsizetype(size));
    parseUnderOwnName(input);
    if (rechecksum(input))
        parseUnderOwnName(input);
    return 0;
}
