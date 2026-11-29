// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where the engine gets TACT files from: the patch service's two tables and
// the objects a CDN serves by key. Written from behaviour card doc-2
// ("Karta: usługa wersji, CDN i pliki konfiguracyjne"), facts 1 and 4 (what
// is fetched and by which key) and doc-3, section "Zwykły indeks archiwum CDN"
// (an object inside an archive is a byte range of it); public sources:
// https://wowdev.wiki/TACT#HTTP_URLs and https://wowdev.wiki/TACT#Data_Files.
//
// A source only hands over bytes; every check (a config's MD5, a BLTE
// object's keys, an index's footer) is done by the caller on what it gets,
// so a recorded directory and the network are trusted exactly as little.
//
// RecordedSource reads a directory written by bin/record-fixtures, which
// stores every response under a name made of its key and a suffix for its
// kind:
//
//   versions, cdns                      the two patch-service tables
//   <key>.buildconfig, <key>.cdnconfig  the configs a versions row names
//   <ekey>.encoding, <ekey>.install     the encoding table, the install manifest
//   <archive>.index                     an archive index
//   <archive>.<first>-<last>.range      bytes first..last (inclusive, as in the
//                                       HTTP Range header) of an archive
//   <ekey>.loose                        an object stored outside the archives
//
// The network source will implement the same interface over the HTTP client.

#include <QByteArray>
#include <QString>
#include <QStringView>
#include <QtGlobal>

#include "md5.h"
#include "result.h"

namespace tavern {

enum class TactObject : quint8 {
    BuildConfig,
    CdnConfig,
    EncodingTable,
    InstallManifest,
    ArchiveIndex,
    // An object under data/ that is not inside an archive, by its EKey.
    LooseObject,
};

class TactSource {
public:
    virtual ~TactSource();

    // "versions" or "cdns".
    virtual Result<QByteArray> patchTable(QStringView name) = 0;
    virtual Result<QByteArray> object(TactObject kind, const Md5 &key) = 0;
    // `size` bytes of `archive` starting at `offset`. A source returns
    // exactly that many bytes or an error.
    virtual Result<QByteArray> archiveRange(const Md5 &archive, quint64 offset, quint64 size) = 0;
};

class RecordedSource final : public TactSource {
public:
    explicit RecordedSource(QString directory);

    Result<QByteArray> patchTable(QStringView name) override;
    Result<QByteArray> object(TactObject kind, const Md5 &key) override;
    Result<QByteArray> archiveRange(const Md5 &archive, quint64 offset, quint64 size) override;

    // The largest file this source reads, so a wrong path (a device, a huge
    // file) gives an error instead of exhausting memory.
    static constexpr qint64 maxFileSize = qint64(1) << 30;

private:
    Result<QByteArray> readFile(const QString &name) const;

    QString m_directory;
};

} // namespace tavern
