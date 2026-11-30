// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The layout CDN indexes share: blocks of fixed-width entries sorted by
// encoding key, a table of contents (TOC) and a 28-byte footer whose MD5 is
// the index's name. Two kinds use it here: an archive's index
// (archiveindex.h, entries of key, size and offset) and the index of loose
// objects the CDN config names as `file-index` (fileindex.h, entries of key
// and size, the offset field zero bytes wide). Written from behaviour card
// doc-3 ("Karta: BLTE, tabela kodowania, manifest instalacji, indeks
// archiwum"), section "Zwykły indeks archiwum CDN — plik .index"; public
// sources: https://wowdev.wiki/TACT#Archive_Indexes_(.index) (the footer's
// offsetBytes field: "Normally 4 for archive indices, ... and 0 for loose
// file indices"), https://wowdev.wiki/TACT#CDN_Config (file-index: "These
// files have 0-byte archive offset fields") and
// https://cascette-rs.readthedocs.io/en/latest/formats/archives.html;
// checked against the recorded archive indexes in fixtures/ and the loose
// index of build 37.0.2.256589.255790 (own measurement, card doc-3).
//
// Before an entry is kept the reader checks, in this order:
//
// 1. the full MD5 of the footer is the index's name from the CDN config;
// 2. the footer's own checksum (its last 8 bytes, the first 8 bytes of the
//    MD5 of footer[8..20) followed by eight zero bytes);
// 3. the profile: version 1, both reserved bytes zero, 16-byte keys, 8-byte
//    hashes, a non-zero block size, a size field of 1 to 8 bytes and an
//    offset field of 1 to 8 bytes (an archive index) or of none (a loose
//    index);
// 4. that the file is exactly whole blocks plus the TOC plus the footer;
// 5. the TOC's checksum (first 8 bytes of its MD5, the footer's first field)
//    and each block's checksum (first 8 bytes of the MD5 of the whole block,
//    zero padding included), as the TOC lists them;
// 6. every entry: keys rising strictly through the whole index, a non-zero
//    size, offset + size not overflowing, zero padding after the last entry
//    of a block, the block's last key equal to the TOC's, and as many
//    entries in all as the footer counts.

#include <QByteArrayView>
#include <QLatin1StringView>
#include <QList>
#include <QtGlobal>

#include <array>
#include <functional>
#include <optional>

#include "md5.h"
#include "result.h"

namespace tavern {

// The fields of the footer, as read.
struct ArchiveIndexFooter {
    // The first 8 bytes of the MD5 of the TOC.
    std::array<quint8, 8> tocHash{};
    quint8 version = 0;
    // The block size in KiB.
    quint8 blockSizeKiB = 0;
    quint8 offsetBytes = 0;
    quint8 sizeBytes = 0;
    quint8 keyBytes = 0;
    quint8 hashBytes = 0;
    quint32 entryCount = 0;
    std::array<quint8, 8> footerHash{};
};

// The length of the footer of every index this profile reads.
inline constexpr qsizetype archiveIndexFooterSize = 28;

// The number of entries the footer of `data` counts, read without any of
// the checks above (nullopt when it is shorter than a footer): for a budget
// applied before an index is parsed or kept. An index whose entries differ
// from this count does not parse.
std::optional<quint32> archiveIndexEntryCount(QByteArrayView data);

// The offset field of the footer of `data`, read without any check (nullopt
// when it is shorter than a footer): 0 for a loose-object index.
std::optional<quint8> indexOffsetBytes(QByteArrayView data);

namespace detail {

enum class IndexLayout : quint8 {
    // Key, size and offset (offsetBytes 1 to 8).
    Archive,
    // Key and size only (offsetBytes 0).
    Loose,
};

struct BlockIndexShape {
    ArchiveIndexFooter footer;
    // The number of entries in each block.
    QList<qsizetype> blockEntryCounts;
};

// Reads an index of `layout` named `name`, handing every entry to `onEntry`
// (key, size, offset; the offset is 0 in a loose index) in key order, after
// the checks of steps 1 to 5 and the per-entry checks of step 6. `what`
// starts every message ("archive index", "loose-object index"). A wrong name
// or checksum is a Mismatch, a broken layout Malformed, another variant
// Unsupported. `onEntry` may be called for entries of an index that then
// fails a later check; the caller drops what it collected.
Result<BlockIndexShape> readBlockIndex(QByteArrayView data, const Md5 &name, IndexLayout layout, QLatin1StringView what,
                                       const std::function<void(const Md5 &key, quint64 size, quint64 offset)> &onEntry);

} // namespace detail

} // namespace tavern
