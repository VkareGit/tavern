// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Which archive holds an object, and where in it: look the encoding key up
// in the ordinary indexes the CDN config lists; a key no index lists is
// fetched as a loose object. Public sources:
// https://wowdev.wiki/TACT#Archives and
// https://cascette-rs.readthedocs.io/en/latest/protocols/cdn.html.
//
// Built from parsed (so already proven) indexes. Every entry of every index
// is kept in one list sorted by key, so a lookup is one binary search: the
// recorded build lists 97 archives of about a thousand entries each, a few
// MB in all. A key listed by more than one index resolves to the archive
// that comes first in the CDN config's order.
//
// With the CDN config's loose-object index (fileindex.h) the locator also
// knows which objects the CDN keeps loose and their encoded sizes, so a key
// in no archive index is either a listed loose object or on no path of the
// CDN at all; without it (absent, unreadable, failing its checks) a key in
// no archive index is assumed loose, as before, and looseNote() says why.
// An archive index wins over the loose index for a key both list.

#include <QList>
#include <QString>
#include <QtGlobal>

#include <optional>

#include "archiveindex.h"
#include "fileindex.h"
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

    // Whether the loose-object index was read: then a key that neither it
    // nor an archive index lists is known to be on no path of the CDN.
    bool knowsLooseObjects() const { return m_looseKnown; }
    // The encoded size of the loose object `encodingKey`, when the
    // loose-object index lists it.
    std::optional<quint64> looseSize(const Md5 &encodingKey) const;
    qsizetype looseCount() const { return m_loose.size(); }
    // One plain sentence when no loose-object index is in use, saying why;
    // empty when one is.
    const QString &looseNote() const { return m_looseNote; }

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
    QList<FileIndexEntry> m_loose;
    bool m_looseKnown = false;
    QString m_looseNote;
};

// An ArchiveLocator built one index at a time, so each parsed index can be
// dropped once its entries are in, so the whole build's indexes are never
// held at once: add() the
// indexes in CDN config order, then finish().
class ArchiveLocatorBuilder {
public:
    explicit ArchiveLocatorBuilder(QList<Md5> archives) { m_locator.m_archives = std::move(archives); }
    // The index of the archive at `position` in the list given above.
    void add(qsizetype position, const ArchiveIndex &index);
    qsizetype entries() const { return m_locator.m_entries.size(); }
    // The CDN config's loose-object index, already proven.
    void setLoose(const FileIndex &index);
    // Why there is no loose-object index (looseNote()).
    void setLooseNote(QString note) { m_locator.m_looseNote = std::move(note); }
    ArchiveLocator finish();

private:
    ArchiveLocator m_locator;
};

} // namespace tavern
