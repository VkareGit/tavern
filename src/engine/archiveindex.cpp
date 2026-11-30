// SPDX-License-Identifier: GPL-3.0-or-later
#include "archiveindex.h"

#include <algorithm>

namespace tavern {

std::optional<ArchiveIndexEntry> ArchiveIndex::find(const Md5 &encodingKey) const
{
    const auto found = std::lower_bound(m_entries.cbegin(), m_entries.cend(), encodingKey,
                                        [](const ArchiveIndexEntry &entry, const Md5 &key) { return entry.encodingKey < key; });
    if (found == m_entries.cend() || found->encodingKey != encodingKey)
        return std::nullopt;
    return *found;
}

Result<ArchiveIndex> parseArchiveIndex(QByteArrayView data, const Md5 &archive)
{
    ArchiveIndex index;
    // No more than the footer counts, nor than the bytes could hold (the
    // shortest entry is a 16-byte key, a 1-byte size and a 1-byte offset).
    index.m_entries.reserve(qsizetype(std::min<quint64>(archiveIndexEntryCount(data).value_or(0), quint64(data.size() / 18))));
    auto shape = detail::readBlockIndex(data, archive, detail::IndexLayout::Archive, QLatin1StringView("archive index"),
                                        [&index](const Md5 &key, quint64 size, quint64 offset) {
                                            index.m_entries.append(ArchiveIndexEntry{key, size, offset});
                                        });
    if (!shape)
        return shape.error();
    index.m_footer = shape->footer;
    index.m_blockEntryCounts = std::move(shape->blockEntryCounts);
    return index;
}

} // namespace tavern
