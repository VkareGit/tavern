// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The index of an ordinary CDN archive (data/xx/yy/<archive>.index): which
// BLTE objects the archive holds, and the offset and encoded size of each,
// so one object can be fetched with an HTTP range request. Written from
// behaviour card doc-3 ("Karta: BLTE, tabela kodowania, manifest instalacji,
// indeks archiwum"), section "Zwykły indeks archiwum CDN — plik .index",
// checked against the three recorded indexes in
// fixtures/ngdp/37.0.2.256589.255790-eu/*.index; public sources:
// https://wowdev.wiki/TACT#Archive_Indexes_(.index) and
// https://cascette-rs.readthedocs.io/en/latest/formats/archives.html.
//
// Layout: blocks of entries, then a table of contents (TOC), then a 28-byte
// footer. Before an entry is kept the parser checks, in this order:
//
// 1. the full MD5 of the footer is the archive's name from the CDN config;
// 2. the footer's own checksum (its last 8 bytes, the first 8 bytes of the
//    MD5 of footer[8..20) followed by eight zero bytes);
// 3. the profile: version 1, both reserved bytes zero, 16-byte keys, 8-byte
//    hashes, a non-zero block size, size and offset fields of 1 to 8 bytes;
// 4. that the file is exactly whole blocks plus the TOC plus the footer;
// 5. the TOC's checksum (first 8 bytes of its MD5, the footer's first field)
//    and each block's checksum (first 8 bytes of the MD5 of the whole block,
//    zero padding included), as the TOC lists them;
// 6. every entry: keys rising strictly through the whole index, a non-zero
//    size, offset + size not overflowing, zero padding after the last entry
//    of a block, the block's last key equal to the TOC's, and as many
//    entries in all as the footer counts.
//
// The size field is the size of the encoded (BLTE) object, the offset is
// from the start of the archive. The loose-object index (file-index in the
// CDN config) has no offset field; it is Unsupported here.

#include <QByteArrayView>
#include <QList>
#include <QtGlobal>

#include <array>
#include <optional>

#include "md5.h"
#include "result.h"

namespace tavern {

struct ArchiveIndexEntry {
    Md5 encodingKey{};
    // The BLTE object's encoded size, in bytes.
    quint64 size = 0;
    // From the start of the archive, in bytes.
    quint64 offset = 0;
};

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

class ArchiveIndex {
public:
    // The entry for `encodingKey`, or nullopt when this archive does not
    // hold that object.
    std::optional<ArchiveIndexEntry> find(const Md5 &encodingKey) const;

    // Every entry, in key order.
    const QList<ArchiveIndexEntry> &entries() const { return m_entries; }
    const ArchiveIndexFooter &footer() const { return m_footer; }
    qsizetype blockCount() const { return m_blockEntryCounts.size(); }
    // The number of entries in each block.
    const QList<qsizetype> &blockEntryCounts() const { return m_blockEntryCounts; }

private:
    friend Result<ArchiveIndex> parseArchiveIndex(QByteArrayView data, const Md5 &archive);

    QList<ArchiveIndexEntry> m_entries;
    QList<qsizetype> m_blockEntryCounts;
    ArchiveIndexFooter m_footer;
};

// The length of the footer of every index this profile reads.
inline constexpr qsizetype archiveIndexFooterSize = 28;

// The number of entries the footer of `data` counts, read without any of
// the checks above (nullopt when it is shorter than a footer): for a budget
// applied before an index is parsed or kept (third review T23). An index
// whose entries differ from this count does not parse.
std::optional<quint32> archiveIndexEntryCount(QByteArrayView data);

// Reads a whole index fetched by the name `archive`. A wrong name or
// checksum is a Mismatch, a broken layout Malformed, another variant
// Unsupported.
Result<ArchiveIndex> parseArchiveIndex(QByteArrayView data, const Md5 &archive);

} // namespace tavern
