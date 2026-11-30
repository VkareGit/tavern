// SPDX-License-Identifier: GPL-3.0-or-later
#include "contentfetcher.h"

#include <QEventLoop>
#include <QHash>
#include <QSet>

#include <algorithm>
#include <limits>

#include "cdnurl.h"

namespace tavern {

struct ContentFetcher::Job {
    QList<std::shared_ptr<ObjectSink>> objects;
};

ContentFetcher::ContentFetcher(net::Downloader &downloader, ObjectStore &store, FetchOptions options, QObject *parent)
    : QObject(parent), m_downloader(downloader), m_store(store), m_options(std::move(options))
{
}

ContentFetcher::~ContentFetcher()
{
    QObject::disconnect(m_connection);
    QObject::disconnect(m_progressConnection);
    for (const auto &[id, job] : m_jobs)
        m_downloader.cancel(id);
}

FetchItem locateItem(const ObjectRequest &object, const ArchiveLocator &locator)
{
    FetchItem item{object, locator.find(object.encodingKey), std::nullopt, false};
    if (!item.archive && locator.knowsLooseObjects()) {
        item.looseSize = locator.looseSize(object.encodingKey);
        item.unlisted = !item.looseSize;
    }
    return item;
}

void ContentFetcher::start(const QList<FetchItem> &items)
{
    m_report = {};
    m_cancelled = false;
    m_running = true;
    m_clock.start();
    m_sinceProgress.start();
    m_connection = connect(&m_downloader, &net::Downloader::finished, this, &ContentFetcher::onFinished);
    // Progress is reported from the Downloader's progress signal, which it
    // emits where a listener may cancel, never from inside a sink.
    m_progressConnection = connect(&m_downloader, &net::Downloader::progress, this, [this](net::RequestId id, qint64, qint64) {
        if (m_jobs.count(id))
            report(false);
    });

    // One object per content key; those already stored count as done.
    QSet<QString> seen;
    QList<FetchItem> wanted;
    for (const FetchItem &item : items) {
        const QString key = toHex(item.object.contentKey);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        ++m_report.progress.filesTotal;
        m_report.progress.bytesTotal += qint64(item.object.contentSize);
        if (m_store.contains(StoreArea::Content, item.object.contentKey)) {
            ++m_report.progress.filesDone;
            ++m_report.progress.filesAlreadyStored;
            m_report.progress.bytesDone += qint64(item.object.contentSize);
            continue;
        }
        wanted.append(item);
    }

    const auto receivedBytes = [this](qint64 bytes) { received(bytes); };
    auto sinkFor = [&](const FetchItem &item) { return std::make_shared<ObjectSink>(m_store, item.object, receivedBytes); };
    const auto enqueue = [&](net::Request request, QList<std::shared_ptr<ObjectSink>> objects) {
        auto job = std::make_unique<Job>();
        job->objects = std::move(objects);
        ++m_report.requests;
        m_jobs.emplace(m_downloader.enqueue(std::move(request)), std::move(job));
    };

    // Loose objects: one whole body each. Archive members: grouped by
    // archive and sorted by offset, so neighbours can share one range.
    QHash<QString, QList<FetchItem>> byArchive;
    QList<QString> archiveOrder;
    for (const FetchItem &item : std::as_const(wanted)) {
        // The CDN's indexes place it nowhere. It is still asked for once on
        // a guess, as without the loose-object index: an index that lags
        // behind the encoding table must not stop an install the CDN could
        // serve. The body is proven by its keys either way.
        if (item.unlisted)
            ++m_report.unlisted;
        if (!item.archive) {
            const auto path = cdnPath(m_options.cdnPath, CdnArea::Data, item.object.encodingKey);
            net::Request request;
            request.path = path ? *path : QString();
            // The size the plan gives (the encoding table's), else the
            // loose-object index's; either way the body is proven by its
            // keys as it streams, so a wrong size can only fail a request.
            if (item.object.encodedSize)
                request.expectedSize = qint64(*item.object.encodedSize);
            else if (item.looseSize && *item.looseSize <= quint64(std::numeric_limits<qint64>::max()))
                request.expectedSize = qint64(*item.looseSize);
            ++(item.looseSize ? m_report.looseListed : m_report.looseGuessed);
            auto sink = sinkFor(item);
            request.sink = sink;
            enqueue(std::move(request), {sink});
            continue;
        }
        const QString archive = toHex(item.archive->archive);
        if (!byArchive.contains(archive))
            archiveOrder.append(archive);
        byArchive[archive].append(item);
    }
    for (const QString &archive : std::as_const(archiveOrder)) {
        QList<FetchItem> &members = byArchive[archive];
        std::sort(members.begin(), members.end(),
                  [](const FetchItem &a, const FetchItem &b) { return a.archive->offset < b.archive->offset; });
        const auto path = cdnPath(m_options.cdnPath, CdnArea::Data, members.front().archive->archive);
        qsizetype first = 0;
        while (first < members.size()) {
            const quint64 start = members.at(first).archive->offset;
            quint64 end = start + members.at(first).archive->size;
            qsizetype last = first;
            while (m_options.coalesceGap >= 0 && last + 1 < members.size()) {
                const ArchiveLocation &next = *members.at(last + 1).archive;
                if (next.offset < end || next.offset - end > quint64(m_options.coalesceGap)
                    || next.offset + next.size - start > quint64(m_options.maxSpanBytes))
                    break;
                end = next.offset + next.size;
                ++last;
            }
            net::Request request;
            request.path = path ? *path : QString();
            request.range = net::ByteRange{qint64(start), qint64(end - start)};
            if (last == first) {
                auto sink = sinkFor(members.at(first));
                request.sink = sink;
                enqueue(std::move(request), {sink});
            } else {
                QList<SpanSink::Member> span;
                QList<std::shared_ptr<ObjectSink>> objects;
                for (qsizetype i = first; i <= last; ++i) {
                    auto sink = sinkFor(members.at(i));
                    span.append(SpanSink::Member{members.at(i).archive->offset - start, members.at(i).archive->size, sink});
                    objects.append(sink);
                }
                request.sink = std::make_shared<SpanSink>(std::move(span));
                enqueue(std::move(request), objects);
            }
            first = last + 1;
        }
    }
    report(true);
    if (m_jobs.empty())
        QMetaObject::invokeMethod(this, &ContentFetcher::finishIfDone, Qt::QueuedConnection);
}

void ContentFetcher::cancel()
{
    if (!m_running)
        return;
    m_cancelled = true;
    for (const auto &[id, job] : m_jobs)
        m_downloader.cancel(id);
}

void ContentFetcher::received(qint64 bytes)
{
    m_report.progress.bytesReceived += bytes;
}

void ContentFetcher::report(bool force)
{
    if (!force && m_sinceProgress.elapsed() < m_options.progressIntervalMs)
        return;
    m_sinceProgress.restart();
    emit progress(m_report.progress);
}

void ContentFetcher::onFinished(net::RequestId id, const net::Outcome &outcome)
{
    const auto it = m_jobs.find(id);
    if (it == m_jobs.end())
        return;
    const std::unique_ptr<Job> job = std::move(it->second);
    m_jobs.erase(it);
    for (const std::shared_ptr<ObjectSink> &object : job->objects) {
        // A span can fail after some of its members were stored; those
        // count as done, they are proven.
        if (object->stored() || (outcome.ok() && m_store.contains(StoreArea::Content, object->object().contentKey))) {
            ++m_report.progress.filesDone;
            m_report.progress.bytesDone += qint64(object->object().contentSize);
            if (m_options.onStored)
                m_options.onStored(object->object());
        } else if (outcome.error == net::NetError::Cancelled || m_cancelled) {
            // Not counted as failed: the user stopped it.
        } else {
            ++m_report.progress.filesFailed;
            m_report.failures.append(FetchFailure{object->object().contentKey, outcome.ok() ? net::NetError::Mismatch : outcome.error,
                                                  outcome.ok() ? QStringLiteral("not stored") : outcome.message});
        }
    }
    report(true);
    finishIfDone();
}

void ContentFetcher::finishIfDone()
{
    if (!m_running || !m_jobs.empty())
        return;
    m_running = false;
    QObject::disconnect(m_connection);
    QObject::disconnect(m_progressConnection);
    m_report.cancelled = m_cancelled;
    // One flush for every rename of this fetch (objectstore.h).
    if (const Status synced = m_store.sync(); !synced)
        m_report.failures.append(FetchFailure{{}, net::NetError::FileError, synced.error().message});
    m_report.elapsedMs = m_clock.elapsed();
    emit finished(m_report);
}

FetchReport fetchContent(net::Downloader &downloader, ObjectStore &store, const QList<FetchItem> &items,
                         const FetchOptions &options, const std::function<void(const FetchProgress &, ContentFetcher &)> &onProgress)
{
    ContentFetcher fetcher(downloader, store, options);
    QEventLoop loop;
    FetchReport result;
    QObject::connect(&fetcher, &ContentFetcher::finished, &loop, [&](const FetchReport &report) {
        result = report;
        loop.quit();
    });
    if (onProgress)
        QObject::connect(&fetcher, &ContentFetcher::progress, &loop,
                         [&](const FetchProgress &progress) { onProgress(progress, fetcher); });
    fetcher.start(items);
    if (fetcher.running())
        loop.exec();
    return result;
}

} // namespace tavern
