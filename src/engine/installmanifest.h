// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The install manifest (IN): every file of the game for every platform and
// language, with tags that say which of them a given install needs. Written
// from behaviour card doc-3 ("Karta: BLTE, tabela kodowania, manifest
// instalacji, indeks archiwum"), section "IN — manifest i wybór pozycji",
// checked against the decoded fixtures/ngdp/37.0.2.256589.255790-eu/*.install;
// public sources: https://wowdev.wiki/TACT#Install_manifest and
// https://cascette-rs.readthedocs.io/en/latest/formats/install.html.
//
// Layout after BLTE decoding: "IN", version 1, key length 16, the tag count
// and the entry count (big-endian), then the tags (a zero-terminated name, a
// 2-byte type and a bit mask of (entries + 7) / 8 bytes, entry i being bit
// 0x80 >> (i % 8) of byte i / 8), then the entries (a zero-terminated UTF-8
// path, the content key, a 4-byte size) up to the end, with nothing after.
//
// The parser keeps every entry, also when two paths share a content key,
// and every tag, also when two tags share a name: only asking for such a
// name is an error (Ambiguous), so a duplicate the install never uses does
// not stop it.

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "md5.h"
#include "result.h"

namespace tavern {

struct InstallTag {
    QString name;
    // The tag's type or group, whose meaning the product decides (in the
    // recorded manifest OSX is 1, enUS 3, Production 8).
    quint16 type = 0;
    // Exactly (entry count + 7) / 8 bytes; bits past the last entry may be
    // set and mean nothing.
    QByteArray mask;

    // Whether entry `index` carries this tag; false outside the mask.
    bool covers(qsizetype index) const;
};

struct InstallEntry {
    QString path;
    Md5 contentKey{};
    quint32 size = 0;
};

class InstallManifest {
public:
    const QList<InstallTag> &tags() const { return m_tags; }
    const QList<InstallEntry> &entries() const { return m_entries; }

    // The tag called exactly `name`: NotFound when there is none, Ambiguous
    // when there are several.
    Result<const InstallTag *> tag(QStringView name) const;

    // The positions, in manifest order, of the entries that carry every tag
    // in `names` (an AND of their masks). An empty list selects everything.
    Result<QList<qsizetype>> select(const QStringList &names) const;

private:
    friend Result<InstallManifest> parseInstallManifest(QByteArrayView data);

    QList<InstallTag> m_tags;
    QList<InstallEntry> m_entries;
};

// Reads a whole decoded install manifest. A truncated tag or entry, a path
// that is not valid UTF-8, bytes after the last entry, another version or
// key length is an Error, never a crash.
Result<InstallManifest> parseInstallManifest(QByteArrayView data);

} // namespace tavern
