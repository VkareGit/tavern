// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The BLTE decoder of blte.h, as a stream: the object is fed in pieces of
// any size as it arrives from the network, and the content goes out to a
// sink piece by piece, so a file of hundreds of MB passes through a few
// hundred KB of memory. Written from the same behaviour card, doc-3 ("Karta:
// BLTE, tabela kodowania, manifest instalacji, indeks archiwum"), section
// "BLTE — od obiektu CDN do treści"; public sources: https://wowdev.wiki/BLTE
// and https://cascette-rs.readthedocs.io/en/latest/compression/blte.html.
//
// It accepts exactly what decodeBlte accepts (the fuzz harness for BLTE
// checks the two against each other on every input) and checks the same
// things, but in the order the bytes come:
//
// - the 8-byte prefix, then the whole chunk table: its format, its length,
//   the encoding key (MD5 of the header) and the declared sizes against the
//   caller's expectations and limit, all before any content is produced;
// - each chunk as it streams: its mode and the sizes the mode allows when
//   its first byte arrives, then the content (stored bytes or one zlib
//   stream that may not produce more than the chunk declares), and the
//   chunk's MD5 once its last byte is in;
// - at finish(): that the object is complete and, when the caller gave
//   one, that the MD5 of all the content is the content key.
//
// The headerless variant (header size 0, one chunk to the end) can only be
// proven at the end, because its encoding key is the MD5 of the whole
// object.
//
// Stored chunks reach the sink in the pieces they were fed in; zlib output
// in steps of outputStep.
//
// The sink receives bytes before they are proven. It must treat them as
// provisional until finish() succeeds: the content store writes them to a
// temporary file that becomes an object only after that (objectstore.h).
//
// Memory: the chunk table (24 bytes per chunk, at most maxHeaderSize), one
// output buffer of outputStep bytes and zlib's state, whatever the object's
// size. After the first error every call returns that error again.

#include <QByteArray>
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QList>
#include <QtGlobal>

#include <memory>
#include <optional>

#include "blte.h"
#include "md5.h"
#include "result.h"

namespace tavern {

// Where decoded content goes. An error from write() stops the decoder and
// is returned from the feed() that caused it.
class ContentSink {
public:
    virtual ~ContentSink();
    virtual Status write(QByteArrayView content) = 0;
};

// A sink that keeps nothing, for checking an object without its content.
class DiscardSink final : public ContentSink {
public:
    Status write(QByteArrayView) override { return {}; }
};

// A sink that collects the content in memory; for small objects and tests.
class MemorySink final : public ContentSink {
public:
    Status write(QByteArrayView content) override;
    QByteArray content;
};

struct BlteSummary {
    // 0 for the headerless variant.
    quint32 headerSize = 0;
    QList<BlteChunk> chunks;
    quint64 encodedSize = 0;
    quint64 contentSize = 0;
    // The MD5 of the content, computed while it streamed.
    Md5 contentKey{};
};

class BlteStreamDecoder {
public:
    // The longest chunk table accepted: 699 050 chunks, far beyond any real
    // object (a 143 MB file in 64 KiB chunks has about 2 200).
    static constexpr quint32 maxHeaderSize = 16 * 1024 * 1024;
    // The most content handed to the sink in one write().
    static constexpr qsizetype outputStep = 64 * 1024;

    BlteStreamDecoder(BlteExpected expected, ContentSink &sink, BlteLimits limits = {});
    ~BlteStreamDecoder();
    BlteStreamDecoder(const BlteStreamDecoder &) = delete;
    BlteStreamDecoder &operator=(const BlteStreamDecoder &) = delete;

    // The next bytes of the object, in order.
    Status feed(QByteArrayView bytes);
    // The object is complete: checks that nothing is missing and the content
    // key. Call once.
    Result<BlteSummary> finish();

    // Bytes of the object fed so far, and of content produced so far.
    quint64 consumed() const { return m_consumed; }
    quint64 produced() const { return m_produced; }
    bool failed() const { return m_error.has_value(); }

private:
    struct Entry {
        quint32 encodedSize = 0;
        quint32 decodedSize = 0;
        Md5 checksum{};
    };
    enum class Stage { Prefix, Table, Chunks, Headerless, Done };

    Status fail(Error error);
    Status takeTable();
    Status startChunk(char mode);
    Status chunkBytes(QByteArrayView bytes);
    Status endChunk();
    Status deliver(QByteArrayView content);
    Status inflateSome(QByteArrayView input, quint64 limit, const QString &what);
    Status finishHeaderless();

    BlteExpected m_expected;
    ContentSink &m_sink;
    BlteLimits m_limits;
    std::optional<Error> m_error;
    bool m_finished = false;

    Stage m_stage = Stage::Prefix;
    QByteArray m_header;
    quint32 m_headerSize = 0;
    QList<Entry> m_entries;
    QList<BlteChunk> m_chunks;

    // The chunk in progress.
    qsizetype m_chunk = 0;
    quint64 m_chunkIn = 0;
    quint64 m_chunkOut = 0;
    char m_mode = 0;
    QCryptographicHash m_chunkHash{QCryptographicHash::Md5};

    // zlib, for the chunk in progress; opaque here so zlib.h stays out of
    // this header.
    struct Inflater;
    std::unique_ptr<Inflater> m_inflater;
    QByteArray m_output;

    // The headerless variant: the MD5 of the whole object.
    QCryptographicHash m_objectHash{QCryptographicHash::Md5};
    QCryptographicHash m_contentHash{QCryptographicHash::Md5};
    quint64 m_consumed = 0;
    quint64 m_produced = 0;
};

// Streams `object` through a BlteStreamDecoder in pieces of `step` bytes
// (all at once for 0). For tests and for objects already in memory.
Result<BlteSummary> decodeBlteStreamed(QByteArrayView object, const BlteExpected &expected, ContentSink &sink,
                                       const BlteLimits &limits = {}, qsizetype step = 0);

} // namespace tavern
