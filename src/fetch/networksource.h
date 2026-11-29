#pragma once

// TactSource over the network: the patch service's two tables and every
// object a build's CDN serves, through the download layer (src/net), each
// proven before it is returned. Written from behaviour card doc-2 ("Karta:
// usługa wersji, CDN i pliki konfiguracyjne": facts 1 to 5, the version
// service, the cdns row, the URL shape, a config's MD5) and doc-3 ("Karta:
// BLTE, tabela kodowania, manifest instalacji, indeks archiwum": an object's
// encoding key, an index's footer, a range out of an archive); public
// sources: https://wowdev.wiki/TACT#HTTP_URLs and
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
//                           not match the real lengths (doc-2 fact 8)
//   loose object, range     only the length; the caller decodes them
//
// With a store, proven configs, the two BLTE metadata objects and the
// archive indexes are kept in it and read from it next time instead of the
// network (objectstore.h). The patch tables are never cached: they say
// which build is current.
//
// The calls block: each spins a local event loop (net/fetch.h) until its
// requests end, so this needs a QCoreApplication and must be used from one
// thread. Large objects never go through here into memory; contentfetcher.h
// streams them into the store.

#include <QList>
#include <QString>
#include <QUrl>

#include <memory>
#include <optional>

#include "archivelocator.h"
#include "downloader.h"
#include "objectstore.h"
#include "request.h"
#include "tactsource.h"
#include "versionservice.h"

namespace tavern {

struct NetworkSourceOptions {
    // Base URLs of the patch service; a table is "{base}/{product}/{name}".
    QList<QUrl> patchService{QUrl(QStringLiteral("http://us.patch.battle.net:1119"))};
    QString product = QStringLiteral("hsb");
    // The cdns row to use.
    QString region;
    // Empty: "http://{host}" for each host of the region's cdns row, in its
    // order (doc-2 fact 3). Tests point this at a local server.
    QList<QUrl> cdnMirrors;
    // Empty: the row's Path.
    QString cdnPath;
    net::Settings settings;
    // The most bytes any one response kept in memory may have.
    qint64 maxObjectBytes = qint64(64) << 20;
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
    Result<ArchiveLocator> locateArchives(const QList<Md5> &archives);

    // The CDN downloader and data path, set up from the cdns table (fetched
    // once) on first use.
    Result<net::Downloader *> cdnDownloader();
    Result<QString> cdnPath();

    // Requests that ended, successful or not, and how many of the objects
    // asked for came from the store; for tests and logs.
    qint64 networkRequests() const { return m_networkRequests; }
    qint64 storeHits() const { return m_storeHits; }

private:
    Status setUpCdn();
    // A whole body into memory, proven for `key` in `area` by the sink
    // before the response counts.
    net::Request provenRequest(const QString &path, StoreArea area, const Md5 &key) const;

    NetworkSourceOptions m_options;
    ObjectStore *m_store = nullptr;
    std::unique_ptr<net::Downloader> m_patch;
    std::unique_ptr<net::Downloader> m_cdn;
    QString m_cdnPath;
    std::optional<QByteArray> m_cdnsTable;
    qint64 m_networkRequests = 0;
    qint64 m_storeHits = 0;
};

} // namespace tavern
