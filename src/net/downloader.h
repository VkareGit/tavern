// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Runs download requests against a list of mirrors, at most Settings::parallel
// at a time, and ends each one with exactly one finished() signal.
//
// Why it exists: in the earlier launcher a hung connection could stop an
// install for good and Stop did nothing (task 22). Here no wait is unbounded:
//
//   - every attempt has a connect timer (lookup, connect, request sent) and a
//     stall timer (no byte for stallTimeout, restarted by every byte), and the
//     body is capped, so even a server that sends one byte just before each
//     stall deadline is cut off after connectTimeout + cap * stallTimeout;
//     a silent or dead one after connectTimeout or stallTimeout;
//   - the number of attempts is at most 1 + retries + number of mirrors, and
//     every pause between them is at most maxRetryDelay;
//   - cancel() ends a request (queued, waiting for a retry, or in flight) at
//     once; finished() follows on the next turn of the event loop.
//
// How it is driven: it is a QObject that lives in one thread and needs that
// thread's Qt event loop to run (QCoreApplication::exec(), a QEventLoop, or
// the blocking helper in fetch.h, which spins a local loop for the command
// line). All its functions must be called from that thread; finished() and
// progress() are emitted there. No display or GUI loop is involved.
//
// Do not delete the Downloader from a slot connected to its own signals; use
// deleteLater(). Deleting it aborts every request without emitting anything.
//
// Written from: RFC 9110 (HTTP semantics; https://www.rfc-editor.org/rfc/rfc9110)
// for what a status means (404 and 410 "not on this host", 408 and 5xx
// "not now", section 15) and for range requests (section 14), RFC 6585
// section 4 for 429, card doc-2 fact 3 for the mirror list (try the next
// host), and Qt's QNetworkAccessManager documentation. The timeouts, the
// retry limits and the cancel behaviour are the project's own design for
// task 22 ("Klient HTTP z limitami czasu, ponawianiem, zakresami i
// anulowaniem"), checked by tests/net against a local server
// (tests/net/testserver.cpp), never the network.

#include "mirrorlist.h"
#include "netresult.h"
#include "request.h"

#include <QObject>

#include <deque>
#include <map>
#include <memory>
#include <vector>

class QNetworkAccessManager;

namespace tavern::net {

using RequestId = quint64;

class Downloader : public QObject {
    Q_OBJECT

public:
    explicit Downloader(QList<QUrl> mirrors, Settings settings = {}, QObject *parent = nullptr);
    ~Downloader() override;

    // Queues a request and returns its id; it starts when a slot is free.
    // An unusable request still gets an id and ends with InvalidRequest.
    RequestId enqueue(Request request);

    // Ends the request with Cancelled. Returns false if the id is unknown or
    // already finished. finished() is emitted on the next turn of the loop,
    // never from inside cancel().
    bool cancel(RequestId id);
    void cancelAll();

    // Requests not yet finished (queued, running or waiting for a retry).
    int unfinished() const { return int(m_jobs.size()); }

    const Settings &settings() const { return m_settings; }
    // The mirrors in their current order, best first.
    QList<QUrl> mirrorOrder() const { return m_mirrors.orderedBases(); }

signals:
    // Bytes received so far in the current attempt, and the length expected
    // (range length, expected size or Content-Length), or -1 if unknown.
    // A retry starts again from 0.
    void progress(tavern::net::RequestId id, qint64 received, qint64 total);
    void finished(tavern::net::RequestId id, const tavern::net::Outcome &outcome);

private:
    struct Attempt;
    struct Job;
    struct Slot;

    Job *job(RequestId id);
    void schedulePump();
    void pump();
    void startAttempt(Job &job, Slot &slot);
    void onMetaData(RequestId id);
    void onReadyRead(RequestId id);
    void onReplyFinished(RequestId id);
    bool checkHeaders(Job &job);
    bool readBody(Job &job);
    void reportProgress(Job &job, bool force);
    void failAttempt(Job &job, NetError kind, const QString &message);
    void succeed(Job &job);
    void discardAttempt(Job &job);
    void finishJob(RequestId id, Outcome outcome);
    void finishLater(RequestId id, Outcome outcome);
    Outcome failureOutcome(const Job &job) const;
    std::chrono::milliseconds retryPause(int retry) const;

    Settings m_settings;
    MirrorList m_mirrors;
    std::vector<std::unique_ptr<Slot>> m_slots;
    std::map<RequestId, std::unique_ptr<Job>> m_jobs;
    std::deque<RequestId> m_queue;
    RequestId m_nextId = 1;
    bool m_pumpScheduled = false;
};

} // namespace tavern::net
