// SPDX-License-Identifier: GPL-3.0-or-later
#include "fileindex.h"

#include <algorithm>

namespace tavern {

std::optional<FileIndexEntry> FileIndex::find(const Md5 &encodingKey) const
{
    const auto found = std::lower_bound(m_entries.cbegin(), m_entries.cend(), encodingKey,
                                        [](const FileIndexEntry &entry, const Md5 &key) { return entry.encodingKey < key; });
    if (found == m_entries.cend() || found->encodingKey != encodingKey)
        return std::nullopt;
    return *found;
}

Result<FileIndex> parseFileIndex(QByteArrayView data, const Md5 &name)
{
    FileIndex index;
    // No more than the footer counts, nor than the bytes could hold (the
    // shortest entry is a 16-byte key and a 1-byte size).
    index.m_entries.reserve(qsizetype(std::min<quint64>(archiveIndexEntryCount(data).value_or(0), quint64(data.size() / 17))));
    auto shape = detail::readBlockIndex(data, name, detail::IndexLayout::Loose, QLatin1StringView("loose-object index"),
                                        [&index](const Md5 &key, quint64 size, quint64) {
                                            index.m_entries.append(FileIndexEntry{key, size});
                                        });
    if (!shape)
        return shape.error();
    index.m_footer = shape->footer;
    index.m_blockEntryCounts = std::move(shape->blockEntryCounts);
    return index;
}

} // namespace tavern
