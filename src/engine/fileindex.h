// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The index of loose objects: the CDN config's `file-index = <name>` (and
// `file-index-size`, its length) names one index, served as
// data/xx/yy/<name>.index like an archive's, that lists every BLTE object
// the CDN keeps outside the archives, with its encoded size. Written from
// https://wowdev.wiki/TACT#CDN_Config ("file-index: CDN key of .index file
// for unarchived files. These files have 0-byte archive offset fields"),
// https://wowdev.wiki/TACT#Archive_Indexes_(.index) (offsetBytes "0 for
// loose file indices") and behaviour cards doc-2 (fact 7, the CDN config's
// fields) and doc-3 (the index layout); checked against the loose index of
// build 37.0.2.256589.255790 (9530fc99df2d8ee12b032562f62a9098, own
// measurement 2026-11-30, card doc-3): version 1, 4 KiB blocks, a zero-byte
// offset field, 4-byte sizes, 16-byte keys and 8-byte hashes, so 20-byte
// entries, 204 to a block with 16 bytes of zero padding; 376 blocks, 76 543
// entries, 1 549 148 bytes, every checksum as in an archive index.
//
// The layout and the checks are those of every block index (blockindex.h);
// only the entries differ: an encoding key and the object's encoded size,
// big-endian, no offset.

#include <QByteArrayView>
#include <QList>
#include <QtGlobal>

#include <optional>

#include "blockindex.h"
#include "md5.h"
#include "result.h"

namespace tavern {

struct FileIndexEntry {
    Md5 encodingKey{};
    // The loose BLTE object's encoded size: the length of its body.
    quint64 size = 0;
};

class FileIndex {
public:
    // The entry for `encodingKey`, or nullopt when the CDN keeps no loose
    // object of that key.
    std::optional<FileIndexEntry> find(const Md5 &encodingKey) const;

    // Every entry, in key order.
    const QList<FileIndexEntry> &entries() const { return m_entries; }
    const ArchiveIndexFooter &footer() const { return m_footer; }
    qsizetype blockCount() const { return m_blockEntryCounts.size(); }
    // The number of entries in each block.
    const QList<qsizetype> &blockEntryCounts() const { return m_blockEntryCounts; }

private:
    friend Result<FileIndex> parseFileIndex(QByteArrayView data, const Md5 &name);

    QList<FileIndexEntry> m_entries;
    QList<qsizetype> m_blockEntryCounts;
    ArchiveIndexFooter m_footer;
};

// Reads a whole loose-object index fetched by the name `name`. A wrong name
// or checksum is a Mismatch, a broken layout Malformed, another variant (an
// archive index among them) Unsupported.
Result<FileIndex> parseFileIndex(QByteArrayView data, const Md5 &name);

} // namespace tavern
