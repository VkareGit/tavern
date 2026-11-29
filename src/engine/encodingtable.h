// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The encoding table (EN): from a file's content key (the MD5 of its bytes)
// to the encoding key its BLTE object is stored under on the CDN, and from an
// encoding key to the size of that object. Written from behaviour card doc-3
// ("Karta: BLTE, tabela kodowania, manifest instalacji, indeks archiwum"),
// section "EN — tabela kodowania po zdjęciu BLTE", checked against the
// decoded fixtures/ngdp/37.0.2.256589.255790-eu/*.encoding; public sources:
// https://wowdev.wiki/TACT#Encoding_table and
// https://cascette-rs.readthedocs.io/en/latest/formats/encoding.html.
//
// parseEncodingTable takes the table after BLTE decoding and checks all of
// it before returning: the header (version 1, 16-byte keys, no flags,
// non-zero page sizes), every section against the buffer, the full MD5 of
// every page including its padding, that each page starts with the key its
// index names, that keys rise strictly through the whole table (across page
// boundaries too), that the padding after the last record of a page is zero,
// and that every ESpec number points into the ESpec dictionary. Every record
// is then kept in key order, so a lookup is a binary search over all of them
// (46 320 keys in the recorded build): the same answer the card's "last page
// whose first key is <= the key" search gives, without a second level.

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QString>
#include <QtGlobal>

#include <optional>
#include <span>

#include "md5.h"
#include "result.h"

namespace tavern {

// One record of a content-key page.
struct EncodingContent {
    Md5 contentKey{};
    // The decoded size of the file, in bytes (40 bits in the table).
    quint64 contentSize = 0;
    // Every encoding key of this content: each one names a BLTE object that
    // decodes to the same bytes. At least one.
    std::span<const Md5> encodingKeys;
};

// One record of an encoding-key page.
struct EncodingObject {
    Md5 encodingKey{};
    // The number of the ESpec string (how the object was encoded) in
    // EncodingTable::especs().
    quint32 especIndex = 0;
    // The size of the BLTE object on the CDN, in bytes (40 bits).
    quint64 encodedSize = 0;
};

class EncodingTable {
public:
    // The record for `contentKey`, or nullopt. The span inside points into
    // this table and stays valid as long as the table does.
    std::optional<EncodingContent> findContent(const Md5 &contentKey) const;
    std::optional<EncodingObject> findEncoded(const Md5 &encodingKey) const;

    qsizetype contentCount() const { return m_content.size(); }
    qsizetype encodedCount() const { return m_encoded.size(); }
    // The record at `index` in key order, 0 <= index < contentCount().
    EncodingContent contentAt(qsizetype index) const;
    const QList<EncodingObject> &encodedObjects() const { return m_encoded; }

    quint32 contentPageCount() const { return m_contentPages; }
    quint32 encodedPageCount() const { return m_encodedPages; }
    // Page sizes in bytes (the header gives KiB).
    quint32 contentPageSize() const { return m_contentPageSize; }
    quint32 encodedPageSize() const { return m_encodedPageSize; }

    // The ESpec dictionary, in table order.
    const QList<QString> &especs() const { return m_especs; }
    // The ESpec of the table itself, the bytes after the last page.
    const QByteArray &tableEspec() const { return m_tableEspec; }

private:
    friend Result<EncodingTable> parseEncodingTable(QByteArrayView data);

    struct ContentRecord {
        Md5 contentKey{};
        quint64 contentSize = 0;
        qsizetype firstKey = 0;
        qsizetype keyCount = 0;
    };

    QList<ContentRecord> m_content;
    QList<Md5> m_encodingKeys;
    QList<EncodingObject> m_encoded;
    QList<QString> m_especs;
    QByteArray m_tableEspec;
    quint32 m_contentPages = 0;
    quint32 m_encodedPages = 0;
    quint32 m_contentPageSize = 0;
    quint32 m_encodedPageSize = 0;
};

// Reads a whole decoded encoding table. Any break of the format is an Error
// (Malformed, Mismatch for a page checksum or a first key, Unsupported for
// another version, key length or flag), never a crash.
Result<EncodingTable> parseEncodingTable(QByteArrayView data);

} // namespace tavern
