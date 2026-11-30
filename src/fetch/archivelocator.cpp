// SPDX-License-Identifier: GPL-3.0-or-later
#include "archivelocator.h"

#include <algorithm>

namespace tavern {

ArchiveLocator ArchiveLocator::build(const QList<Md5> &archives, const QList<ArchiveIndex> &indexes)
{
    ArchiveLocator locator;
    const qsizetype count = std::min(archives.size(), indexes.size());
    locator.m_archives = archives.first(count);
    qsizetype total = 0;
    for (qsizetype i = 0; i < count; ++i)
        total += indexes.at(i).entries().size();
    locator.m_entries.reserve(total);
    for (qsizetype i = 0; i < count; ++i)
        for (const ArchiveIndexEntry &entry : indexes.at(i).entries())
            locator.m_entries.append(Entry{entry.encodingKey, quint32(i), entry.offset, entry.size});
    // Stable, so of equal keys the one from the earliest archive stays first
    // and survives the deduplication.
    std::stable_sort(locator.m_entries.begin(), locator.m_entries.end(), [](const Entry &a, const Entry &b) { return a.key < b.key; });
    const auto end = std::unique(locator.m_entries.begin(), locator.m_entries.end(),
                                 [](const Entry &a, const Entry &b) { return a.key == b.key; });
    locator.m_entries.erase(end, locator.m_entries.end());
    return locator;
}

void ArchiveLocatorBuilder::add(qsizetype position, const ArchiveIndex &index)
{
    for (const ArchiveIndexEntry &entry : index.entries())
        m_locator.m_entries.append(ArchiveLocator::Entry{entry.encodingKey, quint32(position), entry.offset, entry.size});
}

void ArchiveLocatorBuilder::setLoose(const FileIndex &index)
{
    // In key order already: the parse checks that the keys rise.
    m_locator.m_loose = index.entries();
    m_locator.m_looseKnown = true;
    m_locator.m_looseNote.clear();
}

ArchiveLocator ArchiveLocatorBuilder::finish()
{
    using Entry = ArchiveLocator::Entry;
    // Stable, so of equal keys the one from the earliest archive stays first
    // and survives the deduplication.
    std::stable_sort(m_locator.m_entries.begin(), m_locator.m_entries.end(), [](const Entry &a, const Entry &b) { return a.key < b.key; });
    const auto end = std::unique(m_locator.m_entries.begin(), m_locator.m_entries.end(),
                                 [](const Entry &a, const Entry &b) { return a.key == b.key; });
    m_locator.m_entries.erase(end, m_locator.m_entries.end());
    m_locator.m_entries.squeeze();
    return std::move(m_locator);
}

std::optional<ArchiveLocation> ArchiveLocator::find(const Md5 &encodingKey) const
{
    const auto it = std::lower_bound(m_entries.begin(), m_entries.end(), encodingKey,
                                     [](const Entry &entry, const Md5 &key) { return entry.key < key; });
    if (it == m_entries.end() || it->key != encodingKey)
        return std::nullopt;
    return ArchiveLocation{m_archives.at(it->archive), it->offset, it->size};
}

std::optional<quint64> ArchiveLocator::looseSize(const Md5 &encodingKey) const
{
    const auto it = std::lower_bound(m_loose.begin(), m_loose.end(), encodingKey,
                                     [](const FileIndexEntry &entry, const Md5 &key) { return entry.encodingKey < key; });
    if (it == m_loose.end() || it->encodingKey != encodingKey)
        return std::nullopt;
    return it->size;
}

} // namespace tavern
