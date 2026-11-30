// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Fetches the content of many files into the store, in parallel, each one
// decoded and proven as it streams (objectsinks.h), with progress in bytes
// and files and cancellation. Written from https://wowdev.wiki/TACT (an
// object out of an archive is the byte range its index gives, fetched from
// the archive's URL without a suffix; a key in no index is a loose object
// under its own encoding key; the URLs, cdnurl.h), checked against the
// recorded build.
//
// Where an object is comes from the locator (archivelocator.h): a member of
// an archive, a loose object the loose-object index lists (its size known
// before the request), or, when that index was read, on no path of the CDN,
// which fails at once without a request. Without the loose-object index a
// key in no archive index is asked for as a loose object on a guess: the
// request is the only way to learn whether it is there, and a missing one
// costs a not-found answer from every mirror. The report counts both kinds.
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
// index that holds files of this install (76ac32f6..., recorded): its objects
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
    FetchItem() = default;
    FetchItem(ObjectRequest object, std::optional<ArchiveLocation> archive, std::optional<quint64> looseSize = std::nullopt,
              bool unlisted = false)
        : object(std::move(object)), archive(std::move(archive)), looseSize(looseSize), unlisted(unlisted)
    {
    }

    ObjectRequest object;
    // Inside an archive, or nullopt for a loose object.
    std::optional<ArchiveLocation> archive;
    // For a loose object the loose-object index lists: its encoded size
    // there. nullopt for a loose object asked for on a guess (no such index
    // was read).
    std::optional<quint64> looseSize;
    // Listed neither by an archive index nor by the loose-object index that
    // was read: reported failed without a request.
    bool unlisted = false;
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
    // the whole game pile up there. Runs from the Downloader's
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
    // Of those, loose objects the loose-object index listed, and loose
    // objects asked for on a guess because no such index was read.
    qint64 looseListed = 0;
    qint64 looseGuessed = 0;
    // Objects on no path of the CDN by its indexes: asked for on a guess
    // all the same (they count in looseGuessed too).
    qint64 unlisted = 0;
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

// The item for `object`: an archive member where an archive index lists
// its key; otherwise a listed loose object, an unlisted one (when the
// locator read the loose-object index) or a loose object on a guess (when
// it did not).
FetchItem locateItem(const ObjectRequest &object, const ArchiveLocator &locator);

} // namespace tavern
