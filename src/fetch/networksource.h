// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// TactSource over the network: the patch service's two tables and every
// object a build's CDN serves, through the download layer (src/net), each
// proven before it is returned (the version service, the cdns row, the URL
// shape, a config's MD5, an object's encoding key, an index's footer, a
// range out of an archive). Public sources: https://wowdev.wiki/TACT#HTTP_URLs and
// https://cascette-rs.readthedocs.io/en/latest/protocols/cdn.html.
//
// What is proven before a response counts (a failed proof is a Mismatch, so
// the Downloader retries and prefers another mirror):
//
//   build and CDN configs   MD5 of the whole body == the key
//   encoding table, install the whole BLTE object against its encoding key
//   manifest                (header MD5, every chunk's MD5, modes, zlib)
//   archive index           footer, TOC and every block against the archive
//                           name; never by archives-index-size, which does
//                           not match the real lengths (measured on all 97
//                           indexes of the recorded build)
//   loose-object index      the same, against the CDN config's file-index
//   loose object, range     only the length; the caller decodes them
//
// Where trust starts. The versions table names
// the build config and CDN config by their MD5; from there every byte is
// proven by a hash chain (configs by their MD5, the encoding table and
// install manifest by their encoding keys, every file by its content key).
// So the two patch tables are the anchor, and they are fetched over HTTPS
// with the certificate checked (Qt's default; no error is ignored) from
// Blizzard's version service, https://{region}.version.battle.net/v2/products
// /hsb/{versions,cdns}, which serves the same bytes as the plain-HTTP patch
// service (measured 2026-11-29 for us, eu, kr and tw). There is no silent
// fallback to http for them: the default list holds only https hosts, and
// patchServiceAuthenticated() says false when a caller (a test, a mirror
// given on the command line) names a plain-http one. Bulk data (configs,
// indexes, archives) still comes over plain http from the CDN hosts the
// authenticated cdns table names, because each byte of it is proven against
// a key that came through the authenticated table. The hash chain is MD5
// (Blizzard's choice): forging an object would need an MD5 second preimage.
//
// With a store, proven configs, the two BLTE metadata objects and the
// archive indexes are kept in it and read from it next time instead of the
// network (objectstore.h). The patch tables are never cached: they say
// which build is current.
//
// The calls block: each spins a local event loop (net/fetch.h) until its
// requests end, so this needs a QCoreApplication and must be used from one
// thread. With a cancel token a cancel ends every
// request of the source at once, in flight, queued or waiting for a retry,
// and every call after it fails without asking the network: closing the
// window does not wait out a metadata request's timeouts. Large objects never go through here into memory; contentfetcher.h
// streams them into the store.

#include <QList>
#include <QString>
#include <QUrl>

#include <memory>
#include <optional>
#include <utility>

#include "archivelocator.h"
#include "canceltoken.h"
#include "downloader.h"
#include "fileindex.h"
#include "objectstore.h"
#include "request.h"
#include "tactsource.h"
#include "versionservice.h"

namespace tavern {

// https://{us,eu,kr}.version.battle.net/v2/products: Blizzard's version
// service, the same tables as the plain-http patch service, over TLS
// (us, eu, kr and tw answered with identical bytes; cn did not answer).
QList<QUrl> defaultPatchService();
// Whether every URL is https (the certificate is checked by the download
// layer), so the build named by the versions table is Blizzard's.
bool patchServiceAuthenticated(const QList<QUrl> &patchService);

struct NetworkSourceOptions {
    // Base URLs of the patch service; a table is "{base}/{product}/{name}".
    // The default is Blizzard's version service over https
    // (defaultPatchService); every host serves the same table, with a row
    // per region.
    QList<QUrl> patchService = defaultPatchService();
    QString product = QStringLiteral("hsb");
    // The cdns row to use.
    QString region;
    // Empty: "http://{host}" for each host of the region's cdns row, in its
    // order. Tests point this at a local server.
    QList<QUrl> cdnMirrors;
    // Empty: the row's Path.
    QString cdnPath;
    net::Settings settings;
    // The most bytes any one response kept in memory may have.
    qint64 maxObjectBytes = qint64(64) << 20;
    // All archive indexes of a build together: their bytes and their entries. The recorded build has 97 indexes of
    // 2.6 MB with 84 871 distinct entries; these limits are about 60 and 47
    // times that. The indexes are read in batches of indexBatch, so at most
    // one batch of raw bytes and one parsed index are held at once: for the
    // recorded build the peak resident memory of locateArchives went from
    // +106 MB (all bodies and parsed indexes at once) to +15 MB (measured
    // 2026-11-29 with build/record-cache, VmHWM).
    qint64 maxIndexBytesTotal = qint64(160) << 20;
    qint64 maxIndexEntriesTotal = 4'000'000;
    int indexBatch = 16;
    // Cancels every request of the source (the patch service's and the
    // CDN's); null: none. It must outlive the source.
    const CancelToken *cancel = nullptr;
};

class NetworkSource final : public TactSource {
public:
    explicit NetworkSource(NetworkSourceOptions options, ObjectStore *store = nullptr);
    ~NetworkSource() override;

    Result<QByteArray> patchTable(QStringView name) override;
    Result<QByteArray> object(TactObject kind, const Md5 &key) override;
    Result<QByteArray> archiveRange(const Md5 &archive, quint64 offset, quint64 size) override;

    // The indexes of `archives`, fetched in parallel (or read from the
    // store), each proven, as one lookup. Fails if any index cannot be had.
    // Then the loose-object index `fileIndex` (fileindex.h), within what is
    // left of the same budgets, so the lookup also knows which objects are
    // loose. That one is optional: when it is not given, cannot be fetched,
    // fails its checks or does not fit the budgets, the lookup works as
    // without it and its looseNote() says so in one sentence. Only a cancel
    // fails the call.
    Result<ArchiveLocator> locate(const QList<Md5> &archives, const std::optional<Md5> &fileIndex);
    // locate() with the loose-object index of the CDN config this source
    // returned last (object(), from the network or the store) whose archive
    // list is `archives`; without one when it returned no such config.
    Result<ArchiveLocator> locateArchives(const QList<Md5> &archives);

    // The CDN downloader and data path, set up from the cdns table (fetched
    // once) on first use.
    Result<net::Downloader *> cdnDownloader();
    Result<QString> cdnPath();

    // Requests that ended, successful or not, and how many of the objects
    // asked for came from the store; for tests and logs.
    qint64 networkRequests() const { return m_networkRequests; }
    // The patch service URLs in use and whether all of them are https.
    const QList<QUrl> &patchService() const { return m_options.patchService; }
    bool patchAuthenticated() const { return patchServiceAuthenticated(m_options.patchService); }
    qint64 storeHits() const { return m_storeHits; }

private:
    Status setUpCdn();
    // A cancelled source asks nothing more.
    std::optional<Error> cancelled(const QString &what) const;
    // A whole body into memory, proven for `key` in `area` by the sink
    // before the response counts.
    net::Request provenRequest(const QString &path, StoreArea area, const Md5 &key) const;
    // The loose-object index `name`, from the store or the network, proven
    // and parsed, its bytes charged to `budgetUsed` against
    // maxIndexBytesTotal and its entries, with `entriesUsed` already held,
    // against maxIndexEntriesTotal.
    Result<FileIndex> looseIndex(const Md5 &name, qint64 &budgetUsed, qsizetype entriesUsed);

    NetworkSourceOptions m_options;
    ObjectStore *m_store = nullptr;
    std::unique_ptr<net::Downloader> m_patch;
    std::unique_ptr<net::Downloader> m_cdn;
    std::unique_ptr<CancelSubscription> m_cancelSubscription;
    QString m_cdnPath;
    std::optional<QByteArray> m_cdnsTable;
    // For every CDN config object() returned: its archive list and its
    // loose-object index (locateArchives).
    QList<std::pair<QList<Md5>, std::optional<Md5>>> m_looseIndexOf;
    qint64 m_networkRequests = 0;
    qint64 m_storeHits = 0;
};

} // namespace tavern
