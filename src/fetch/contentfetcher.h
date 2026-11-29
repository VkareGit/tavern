// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Fetches the content of many files into the store, in parallel, each one
// decoded and proven as it streams (objectsinks.h), with progress in bytes
// and files and cancellation. Written for task 24 from behaviour card doc-3
// ("Karta: BLTE, tabela kodowania, manifest instalacji, indeks archiwum":
// an object out of an archive is the byte range its index gives, fetched
// from the archive's URL without a suffix; a key in no index is a loose
// object under its own encoding key) and doc-2 fact 4 (the URLs).
//
// Each object is one request (an archive member is a range, a loose object
// a whole body), run by the Downloader with its parallel limit, timeouts,
// retries and mirrors. A body that does not prove itself fails its attempt
// as a Mismatch: the mirror is demoted and the object fetched again; an
// object that never proves itself is reported as failed and is not in the
// store. Objects already in the store are not fetched.
//
// Coalescing: members of the same archive that lie at most `coalesceGap`
// bytes apart are fetched as one range (SpanSink) of at most `maxSpanBytes`,
// the bytes between them thrown away. Measured on the one recorded archive
// index that holds files of this install (76ac32f6..., fixtures): its objects
// lie back to back with no gap, 947 of its 1 712 objects are needed, and
// they form 267 runs of neighbours within 4 MB. So the default, gap 0, joins
// only true neighbours: 947 requests become 267 and not one extra byte is
// fetched. A gap of 16 KB would save 21 more requests for 0.4 % more bytes,
// 64 KB 121 more for 4.9 %. Against a local server answering after 30 ms,
// 4 000 neighbouring members took 33 s one by one and 0.7 s coalesced.
//
// Memory: per request in flight, the Downloader's read buffer (1 MB), one
// 256 KB read and the decoder's 64 KB output buffer; nothing grows with the
// object.

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>
#include <map>
#include <memory>
#include <optional>

#include "archivelocator.h"
#include "downloader.h"
#include "objectsinks.h"
#include "objectstore.h"

namespace tavern {

class ObjectSink;

struct FetchItem {
    ObjectRequest object;
    // Inside an archive, or nullopt for a loose object.
    std::optional<ArchiveLocation> archive;
};

struct FetchOptions {
    // The data path on every mirror, e.g. "tpr/hs".
    QString cdnPath;
    // Archive members at most this many bytes apart share one request;
    // negative turns coalescing off.
    qint64 coalesceGap = 0;
    qint64 maxSpanBytes = qint64(4) << 20;
    // At most one progress signal per interval, plus one per finished file.
    qint64 progressIntervalMs = 200;
    // Called once for every object this fetch stored, as soon as its
    // request ends (for a coalesced span, when the span ends), so an
    // installer can move it out of the store at once instead of letting
    // the whole game pile up there (task 25). Runs from the Downloader's
    // finished signal: it may call cancel() on the fetcher, and it may take
    // a little time (other requests wait meanwhile while their stall
    // timers keep counting, so seconds at most).
    // Objects already in the store when start() runs are counted as done
    // and not reported here; the caller knows them before it starts.
    std::function<void(const ObjectRequest &object)> onStored;
};

struct FetchProgress {
    // Distinct objects (two paths with the same content are one object).
    qint64 filesTotal = 0;
    qint64 filesDone = 0;
    qint64 filesFailed = 0;
    // Of those done, how many were already in the store.
    qint64 filesAlreadyStored = 0;
    // Content bytes of the objects, total and stored so far.
    qint64 bytesTotal = 0;
    qint64 bytesDone = 0;
    // Body bytes received from the network, every attempt counted.
    qint64 bytesReceived = 0;
};

struct FetchFailure {
    Md5 contentKey{};
    net::NetError kind = net::NetError::None;
    QString message;
};

struct FetchReport {
    FetchProgress progress;
    QList<FetchFailure> failures;
    bool cancelled = false;
    // HTTP requests sent for content (one per object, or per coalesced
    // span), not counting retries.
    qint64 requests = 0;
    qint64 elapsedMs = 0;

    bool ok() const { return failures.isEmpty() && !cancelled; }
};

class ContentFetcher : public QObject {
    Q_OBJECT

public:
    ContentFetcher(net::Downloader &downloader, ObjectStore &store, FetchOptions options, QObject *parent = nullptr);
    ~ContentFetcher() override;

    // Starts fetching; finished() follows once every object is stored,
    // failed or cancelled. Items with the same content key are fetched once.
    void start(const QList<FetchItem> &items);
    // Cancels every request still running; finished() reports cancelled.
    void cancel();
    bool running() const { return m_running; }

signals:
    void progress(const tavern::FetchProgress &progress);
    void finished(const tavern::FetchReport &report);

private:
    struct Job;
    void onFinished(net::RequestId id, const net::Outcome &outcome);
    void received(qint64 bytes);
    void report(bool force);
    void finishIfDone();

    net::Downloader &m_downloader;
    ObjectStore &m_store;
    FetchOptions m_options;
    std::map<net::RequestId, std::unique_ptr<Job>> m_jobs;
    FetchReport m_report;
    QElapsedTimer m_clock;
    QElapsedTimer m_sinceProgress;
    QMetaObject::Connection m_connection;
    QMetaObject::Connection m_progressConnection;
    bool m_running = false;
    bool m_cancelled = false;
};

// Blocking front end, for the command line and the tests: runs a
// ContentFetcher in a local event loop. `onProgress` may call cancel on the
// fetcher it is given.
FetchReport fetchContent(net::Downloader &downloader, ObjectStore &store, const QList<FetchItem> &items,
                         const FetchOptions &options,
                         const std::function<void(const FetchProgress &, ContentFetcher &)> &onProgress = {});

// The items for `encodingKeys`-style input: archive members where the
// locator knows the key, loose objects otherwise.
FetchItem locateItem(const ObjectRequest &object, const ArchiveLocator &locator);

} // namespace tavern
