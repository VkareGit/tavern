// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The index of an ordinary CDN archive (data/xx/yy/<archive>.index): which
// BLTE objects the archive holds, and the offset and encoded size of each,
// so one object can be fetched with an HTTP range request. Written from the
// public sources https://wowdev.wiki/TACT#Archive_Indexes_(.index) and
// https://cascette-rs.readthedocs.io/en/latest/formats/archives.html, checked
// against the synthetic builds of tests/synthetic and the three indexes of
// a recording of build 37.0.2.256589.255790-eu (*.index; recordings live in
// $TAVERN_RECORDINGS, build/recordings by default, outside the repository).
//
// The layout, the checks made before an entry is kept and their order are
// those of every block index (blockindex.h). The size field is the size of
// the encoded (BLTE) object, the offset is from the start of the archive.
// The loose-object index (file-index in the CDN config) has no offset field;
// it is Unsupported here and read by fileindex.h.

#include <QByteArrayView>
#include <QList>
#include <QtGlobal>

#include <optional>

#include "blockindex.h"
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

// Reads a whole index fetched by the name `archive`. A wrong name or
// checksum is a Mismatch, a broken layout Malformed, another variant
// Unsupported.
Result<ArchiveIndex> parseArchiveIndex(QByteArrayView data, const Md5 &archive);

} // namespace tavern
