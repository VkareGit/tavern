// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The download layer's body sinks (net::BodySink) that turn a response into
// proven objects as it streams. Each one proves what it receives before it
// lets the response succeed, so a wrong body (a dropped connection, a byte
// changed on the way, another object at the right length) fails the
// attempt with Mismatch, the Downloader demotes that mirror and tries
// again, and nothing unproven ever reaches the store.
//
// - ObjectSink: one BLTE object, decoded as it arrives (bltestream.h)
//   straight into a StoreWriter for its content key (objectstore.h).
// - SpanSink: one byte range of an archive that holds several objects back
//   to back (coalesced ranges, see contentfetcher.h); it cuts the stream at
//   the objects' boundaries, gives each one to its own ObjectSink and drops
//   the bytes between them.
// - ProvingMemorySink: a small whole body kept in memory and handed to a
//   proof (a config's MD5, an index's footer) before it counts.
//
// All three can go on after a broken connection (net::BodySink::resume,
// task 60): the decoder, the span's position and the memory are kept as
// they were, and the next bytes continue them. Each proves the whole body
// (the encoding and content keys, every member, the proof), so a resumed
// body that is not the object fails like any wrong body. One that failed
// for its own reason (a wrong byte, a full disk) does not resume.
//
// Written from behaviour card doc-3 ("Karta: BLTE, tabela kodowania,
// manifest instalacji, indeks archiwum": BLTE, the archive index and its
// footer) and card doc-2 (a config is named by its MD5), for task 24
// ("Pobieranie plików luzem i z archiwów"); checked against the recorded
// objects under fixtures/ngdp/37.0.2.256589.255790-eu/ (*.range, *.loose,
// *.index) by tests/fetch.

#include <QByteArray>
#include <QList>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

#include "bltestream.h"
#include "downloader.h"
#include "md5.h"
#include "objectstore.h"
#include "result.h"

namespace tavern {

// What the installer wants of one object: its content (the file) by content
// key, fetched by encoding key, either loose or out of an archive.
struct ObjectRequest {
    Md5 contentKey{};
    Md5 encodingKey{};
    quint64 contentSize = 0;
    std::optional<quint64> encodedSize;
};

// Fail kind for an Error: a local failure stops the request, anything else
// means the bytes are wrong and another attempt may get right ones.
net::NetError netErrorOf(const Error &error);

class ObjectSink final : public net::BodySink {
public:
    // `received` is told how many body bytes arrived, for progress. It is
    // called from inside the Downloader's read loop, so it must only count:
    // cancelling a request or running an event loop from it is not allowed.
    ObjectSink(ObjectStore &store, ObjectRequest object, std::function<void(qint64)> received = {});
    ~ObjectSink() override;

    net::NetError begin(QString &message) override;
    net::NetError write(QByteArrayView bytes, QString &message) override;
    net::NetError end(QString &message) override;
    void abort() override;
    bool resume(qint64 offset) override;

    const ObjectRequest &object() const { return m_object; }
    // The object is in the store (committed by this sink).
    bool stored() const { return m_stored; }

private:
    ObjectStore &m_store;
    ObjectRequest m_object;
    std::function<void(qint64)> m_received;
    std::unique_ptr<StoreWriter> m_writer;
    std::unique_ptr<BlteStreamDecoder> m_decoder;
    // Bytes fed to the decoder since begin(); a failed write ends resuming.
    qint64 m_fed = 0;
    bool m_failed = false;
    bool m_stored = false;
};

class SpanSink final : public net::BodySink {
public:
    struct Member {
        // From the start of the span.
        quint64 offset = 0;
        quint64 size = 0;
        std::shared_ptr<ObjectSink> sink;
    };
    // Members in offset order, not overlapping, inside the span.
    explicit SpanSink(QList<Member> members);

    net::NetError begin(QString &message) override;
    net::NetError write(QByteArrayView bytes, QString &message) override;
    net::NetError end(QString &message) override;
    void abort() override;
    bool resume(qint64 offset) override;

    const QList<Member> &members() const { return m_members; }

private:
    QList<Member> m_members;
    quint64 m_position = 0;
    qsizetype m_current = 0;
    bool m_open = false;
    bool m_failed = false;
};

class ProvingMemorySink final : public net::BodySink {
public:
    using Proof = std::function<Status(QByteArrayView)>;
    ProvingMemorySink(qint64 maxBytes, Proof proof);

    net::NetError begin(QString &message) override;
    net::NetError write(QByteArrayView bytes, QString &message) override;
    net::NetError end(QString &message) override;
    void abort() override;
    bool resume(qint64 offset) override;

    // The proven body, after a successful end().
    const QByteArray &body() const { return m_body; }

private:
    qint64 m_maxBytes = 0;
    Proof m_proof;
    QByteArray m_body;
    bool m_failed = false;
};

} // namespace tavern
