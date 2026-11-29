// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Which archive holds an object, and where in it. Written from behaviour
// card doc-3 ("Karta: BLTE, tabela kodowania, manifest instalacji, indeks
// archiwum"), section "Zwykły indeks archiwum CDN", step 3: look the encoding
// key up in the ordinary indexes the CDN config lists; a key no index lists
// is fetched as a loose object (doc-2 fact 7). Public sources:
// https://wowdev.wiki/TACT#Archives and
// https://cascette-rs.readthedocs.io/en/latest/protocols/cdn.html.
//
// Built from parsed (so already proven) indexes. Every entry of every index
// is kept in one list sorted by key, so a lookup is one binary search: the
// recorded build lists 97 archives of about a thousand entries each, a few
// MB in all. A key listed by more than one index resolves to the archive
// that comes first in the CDN config's order.

#include <QList>
#include <QtGlobal>

#include <optional>

#include "archiveindex.h"
#include "md5.h"

namespace tavern {

struct ArchiveLocation {
    Md5 archive{};
    // Of the encoded (BLTE) object, from the start of the archive.
    quint64 offset = 0;
    quint64 size = 0;
};

class ArchiveLocator {
public:
    // `archives` and `indexes` pair up by position, in CDN config order.
    static ArchiveLocator build(const QList<Md5> &archives, const QList<ArchiveIndex> &indexes);


    std::optional<ArchiveLocation> find(const Md5 &encodingKey) const;
    qsizetype archiveCount() const { return m_archives.size(); }
    // Distinct keys over all indexes.
    qsizetype entryCount() const { return m_entries.size(); }

private:
    friend class ArchiveLocatorBuilder;
    struct Entry {
        Md5 key{};
        quint32 archive = 0;
        quint64 offset = 0;
        quint64 size = 0;
    };
    QList<Md5> m_archives;
    QList<Entry> m_entries;
};

// An ArchiveLocator built one index at a time, so each parsed index can be
// dropped once its entries are in (task 67, review draft 50): add() the
// indexes in CDN config order, then finish().
class ArchiveLocatorBuilder {
public:
    explicit ArchiveLocatorBuilder(QList<Md5> archives) { m_locator.m_archives = std::move(archives); }
    // The index of the archive at `position` in the list given above.
    void add(qsizetype position, const ArchiveIndex &index);
    qsizetype entries() const { return m_locator.m_entries.size(); }
    ArchiveLocator finish();

private:
    ArchiveLocator m_locator;
};

} // namespace tavern
