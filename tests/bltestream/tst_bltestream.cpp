// SPDX-License-Identifier: GPL-3.0-or-later
// The streaming BLTE decoder (src/engine/bltestream.h) against the
// in-memory one (blte.h) and against Blizzard's own keys: the two recorded
// metadata objects and the two recorded archive members and the loose object
// of fixtures/ngdp/37.0.2.256589.255790-eu (index.json gives each one's
// encoding key, content key and size), fed in pieces of every awkward size.
// Then the same tampering the in-memory decoder refuses, and a 200 MB object
// that passes through without its content ever being held.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QtTest>

#include <zlib.h>

#include "blte.h"
#include "bltestream.h"
#include "fixtures.h"
#include "md5.h"

using namespace tavern;
using tavern::test::recordedFile;

namespace {

struct Recorded {
    QString file;
    Md5 encodingKey{};
    Md5 contentKey{};
    quint64 contentSize = 0;
};

// Every BLTE object of the recording with the keys index.json gives (for the
// two metadata objects, the build config's keys, doc-2's table).
QList<Recorded> recordedObjects()
{
    QList<Recorded> objects{
        {QStringLiteral("6d15191971932deee40407ac0b0c0c56.encoding"), *md5FromHex(u"6d15191971932deee40407ac0b0c0c56"),
         *md5FromHex(u"885bc7a88efd9bfc5754b894576de928"), 2964085},
        {QStringLiteral("5022101dc4f7e58e2593e40f0330c6dc.install"), *md5FromHex(u"5022101dc4f7e58e2593e40f0330c6dc"),
         *md5FromHex(u"fb2177ba7265ff0a4b351d6c3956c509"), 4174043},
    };
    const QJsonObject index = QJsonDocument::fromJson(recordedFile(QStringLiteral("index.json"))).object();
    for (const QJsonValue &value : index.value(QLatin1String("files")).toArray()) {
        const QJsonObject file = value.toObject();
        const QString role = file.value(QLatin1String("role")).toString();
        if (role != QLatin1String("selected archive range") && role != QLatin1String("selected loose object"))
            continue;
        objects.append(Recorded{file.value(QLatin1String("file")).toString(),
                                *md5FromHex(file.value(QLatin1String("encoding_key")).toString()),
                                *md5FromHex(file.value(QLatin1String("content_key")).toString()),
                                quint64(file.value(QLatin1String("content_size")).toInteger())});
    }
    return objects;
}

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

// A BLTE object with a 0x0f table from `chunks` (mode byte included).
QByteArray frame(const QList<QByteArray> &chunks, const QList<quint32> &decoded)
{
    QByteArray table;
    QByteArray body;
    for (qsizetype i = 0; i < chunks.size(); ++i) {
        appendU32(table, quint32(chunks.at(i).size()));
        appendU32(table, decoded.at(i));
        const Md5 sum = md5Of(chunks.at(i));
        table.append(reinterpret_cast<const char *>(sum.data()), 16);
        body += chunks.at(i);
    }
    QByteArray header("BLTE");
    appendU32(header, quint32(12 + table.size()));
    header.append('\x0f');
    header.append('\0');
    header.append(static_cast<char>((chunks.size() >> 8) & 0xff));
    header.append(static_cast<char>(chunks.size() & 0xff));
    return header + table + body;
}

Md5 headerKey(const QByteArray &object)
{
    const quint32 size = (quint32(quint8(object.at(4))) << 24) | (quint32(quint8(object.at(5))) << 16)
                         | (quint32(quint8(object.at(6))) << 8) | quint32(quint8(object.at(7)));
    // The whole object when the header size is 0 or does not fit.
    return md5Of(QByteArrayView(object).first(size == 0 || size > quint32(object.size()) ? object.size() : qsizetype(size)));
}

QByteArray zlibOf(const QByteArray &data)
{
    uLongf bound = compressBound(uLong(data.size()));
    QByteArray out(qsizetype(bound), Qt::Uninitialized);
    compress2(reinterpret_cast<Bytef *>(out.data()), &bound, reinterpret_cast<const Bytef *>(data.data()), uLong(data.size()), 6);
    out.resize(qsizetype(bound));
    return out;
}

// Counts what it is given, keeps nothing: the decoder's memory is then all
// that a large object costs.
class CountingSink final : public ContentSink {
public:
    Status write(QByteArrayView content) override
    {
        bytes += quint64(content.size());
        largest = std::max(largest, content.size());
        hash.addData(content);
        return {};
    }
    quint64 bytes = 0;
    qsizetype largest = 0;
    QCryptographicHash hash{QCryptographicHash::Md5};
};

// Binds the result once: QVERIFY2 evaluates its message even on success.
#define VERIFY_OK(expression)                                                                                    \
    do {                                                                                                         \
        const auto &verifyOk = (expression);                                                                     \
        QVERIFY2(verifyOk.ok(), verifyOk.ok() ? "" : qPrintable(verifyOk.error().message));                     \
    } while (false)

} // namespace

class TestBlteStream : public QObject {
    Q_OBJECT

private slots:
    void recordedObjectsInPieces_data();
    void recordedObjectsInPieces();
    void sameVerdictAsInMemoryDecoder();
    void tamperedObjectsAreRefused();
    void expectationsAreChecked();
    void headerlessVariant();
    void sinkErrorStopsTheDecoder();
    void largeObjectStreamsInBoundedMemory();
};

void TestBlteStream::recordedObjectsInPieces_data()
{
    QTest::addColumn<int>("step");
    for (int step : {0, 1, 7, 24, 4096, 65537})
        QTest::newRow(qPrintable(QStringLiteral("step %1").arg(step))) << step;
}

void TestBlteStream::recordedObjectsInPieces()
{
    QFETCH(int, step);
    const QList<Recorded> objects = recordedObjects();
    QCOMPARE(objects.size(), 5);
    for (const Recorded &recorded : objects) {
        const QByteArray object = recordedFile(recorded.file);
        QVERIFY2(!object.isEmpty(), qPrintable(recorded.file));
        // Byte by byte is slow for the two 3 MB metadata objects; they get a
        // 3-byte step instead, which still splits every field.
        const qsizetype pieces = step == 1 && object.size() > 100000 ? 3 : step;
        MemorySink sink;
        const auto summary = decodeBlteStreamed(object,
                                                BlteExpected{recorded.encodingKey, recorded.contentKey, quint64(object.size()),
                                                             recorded.contentSize},
                                                sink, {}, pieces);
        VERIFY_OK(summary);
        QCOMPARE(summary->contentKey, recorded.contentKey);
        QCOMPARE(summary->contentSize, recorded.contentSize);
        QCOMPARE(quint64(sink.content.size()), recorded.contentSize);
        QCOMPARE(md5Of(sink.content), recorded.contentKey);
        const auto whole = decodeBlte(object, BlteExpected{recorded.encodingKey, recorded.contentKey, {}, {}});
        VERIFY_OK(whole);
        QCOMPARE(sink.content, whole->content);
        QCOMPARE(summary->chunks.size(), whole->chunks.size());
        QCOMPARE(summary->headerSize, whole->headerSize);
    }
}

// Single bytes of the recorded install manifest's header and first chunks
// changed one at a time: both decoders must agree on every one.
void TestBlteStream::sameVerdictAsInMemoryDecoder()
{
    const QByteArray original = recordedFile(QStringLiteral("76ac32f6a96482834d4b2e5e55a117cd.233686156-233688311.range"));
    const QByteArray zlibObject = recordedFile(QStringLiteral("839fbe893e28e1e82cd1b8f22b45821c.268435388-268435438.range"));
    QVERIFY(!original.isEmpty() && !zlibObject.isEmpty());
    int agreed = 0;
    for (const QByteArray &base : {original, zlibObject}) {
        for (qsizetype at = 0; at < base.size(); at += std::max<qsizetype>(1, base.size() / 300)) {
            for (const quint8 flip : {quint8(0x01), quint8(0x80)}) {
                QByteArray object = base;
                object[at] = static_cast<char>(object.at(at) ^ flip);
                // The key the object now claims for itself, so the change
                // reaches past the header check where it can.
                const BlteExpected expected{headerKey(object), {}, {}, {}};
                const auto whole = decodeBlte(object, expected);
                MemorySink sink;
                const auto streamed = decodeBlteStreamed(object, expected, sink, {}, 5);
                QVERIFY2(whole.ok() == streamed.ok(), qPrintable(QStringLiteral("byte %1: in memory %2, streamed %3")
                                                                     .arg(at)
                                                                     .arg(whole ? QStringLiteral("ok") : whole.error().message,
                                                                          streamed ? QStringLiteral("ok") : streamed.error().message)));
                if (whole)
                    QCOMPARE(sink.content, whole->content);
                ++agreed;
            }
        }
    }
    QVERIFY(agreed > 600);
}

void TestBlteStream::tamperedObjectsAreRefused()
{
    const QByteArray content(5000, 'x');
    const QByteArray good = frame({QByteArray(1, 'Z') + zlibOf(content), QByteArray(1, 'N') + content}, {5000, 5000});
    const Md5 key = headerKey(good);
    const Md5 contentKey = md5Of(content + content);
    MemorySink ok;
    VERIFY_OK(decodeBlteStreamed(good, BlteExpected{key, contentKey, {}, {}}, ok, {}, 333));

    const auto refuse = [&](QByteArray object, ErrorKind kind, const char *needle, std::optional<Md5> useKey = {}) {
        MemorySink sink;
        const auto result = decodeBlteStreamed(object, BlteExpected{useKey.value_or(key), contentKey, {}, {}}, sink, {}, 333);
        QVERIFY2(!result.ok(), needle);
        QVERIFY2(result.error().kind == kind, qPrintable(result.error().message));
        QVERIFY2(result.error().message.contains(QLatin1String(needle)), qPrintable(result.error().message));
    };
    QByteArray changed = good;
    changed[changed.size() - 1] = 'y';
    refuse(changed, ErrorKind::Mismatch, "chunk 1 does not match its checksum");
    refuse(good.chopped(1), ErrorKind::Malformed, "runs past the end");
    refuse(good + 'x', ErrorKind::Malformed, "bytes follow the last chunk");
    refuse(good, ErrorKind::Mismatch, "is not the encoding key", md5Of("other"));
    QByteArray mode = frame({QByteArray(1, 'E') + content}, {5000});
    refuse(mode, ErrorKind::Unsupported, "mode 'E'", headerKey(mode));
    QByteArray lying = frame({QByteArray(1, 'N') + content}, {4999});
    refuse(lying, ErrorKind::Malformed, "declares 4999 bytes but holds 5000", headerKey(lying));
    QByteArray tooMuch = frame({QByteArray(1, 'Z') + zlibOf(content)}, {4000});
    refuse(tooMuch, ErrorKind::Mismatch, "decodes to more than its declared 4000", headerKey(tooMuch));
    QByteArray cut = frame({QByteArray(1, 'Z') + zlibOf(content).chopped(3)}, {5000});
    refuse(cut, ErrorKind::Malformed, "cut short", headerKey(cut));
    QByteArray trailing = frame({QByteArray(1, 'Z') + zlibOf(content) + 'q'}, {5000});
    refuse(trailing, ErrorKind::Malformed, "follow the end of a zlib stream", headerKey(trailing));
    QByteArray format = good;
    format[8] = 0x10;
    refuse(format, ErrorKind::Unsupported, "format 0x10");
    refuse(QByteArray("BLTX") + good.mid(4), ErrorKind::Malformed, "does not start with 'BLTE'");
    refuse(good.first(5), ErrorKind::Malformed, "shorter than the 8-byte prefix");
    refuse(good.first(40), ErrorKind::Malformed, "header is cut short");
}

void TestBlteStream::expectationsAreChecked()
{
    const QByteArray content(100, 'a');
    const QByteArray object = frame({QByteArray(1, 'N') + content}, {100});
    const Md5 key = headerKey(object);
    MemorySink sink;
    auto result = decodeBlteStreamed(object, BlteExpected{key, md5Of(content), quint64(object.size() - 1), {}}, sink);
    QVERIFY(!result && result.error().message.contains(QLatin1String("longer than the expected")));
    result = decodeBlteStreamed(object, BlteExpected{key, md5Of(content), quint64(object.size() + 1), {}}, sink);
    QVERIFY(!result && result.error().kind == ErrorKind::Malformed);
    result = decodeBlteStreamed(object, BlteExpected{key, md5Of(content), {}, 99}, sink);
    QVERIFY(!result && result.error().message.contains(QLatin1String("declare 100 bytes of content, expected 99")));
    result = decodeBlteStreamed(object, BlteExpected{key, md5Of("x"), {}, {}}, sink);
    QVERIFY(!result && result.error().message.contains(QLatin1String("is not the content key")));
    BlteLimits small;
    small.maxDecodedSize = 50;
    result = decodeBlteStreamed(object, BlteExpected{key, {}, {}, {}}, sink, small);
    QVERIFY(!result && result.error().kind == ErrorKind::TooLarge);
}

void TestBlteStream::headerlessVariant()
{
    const QByteArray content("headerless content");
    for (const char mode : {'N', 'Z'}) {
        QByteArray object("BLTE");
        appendU32(object, 0);
        object += mode;
        object += mode == 'N' ? content : zlibOf(content);
        MemorySink sink;
        const auto result = decodeBlteStreamed(object, BlteExpected{md5Of(object), md5Of(content), {}, quint64(content.size())}, sink, {}, 3);
        VERIFY_OK(result);
        QCOMPARE(sink.content, content);
        QCOMPARE(result->headerSize, 0u);
        MemorySink other;
        const auto wrong = decodeBlteStreamed(object, BlteExpected{md5Of("x"), {}, {}, {}}, other, {}, 3);
        QVERIFY(!wrong && wrong.error().message.contains(QLatin1String("is not its encoding key")));
    }
}

void TestBlteStream::sinkErrorStopsTheDecoder()
{
    class FullDisk final : public ContentSink {
    public:
        Status write(QByteArrayView) override { return makeError(ErrorKind::Io, QStringLiteral("disk full")); }
    } sink;
    const QByteArray object = frame({QByteArray(1, 'N') + QByteArray(10, 'z')}, {10});
    BlteStreamDecoder decoder(BlteExpected{headerKey(object), {}, {}, {}}, sink);
    const Status fed = decoder.feed(object);
    QVERIFY(!fed && fed.error().kind == ErrorKind::Io);
    QVERIFY(decoder.failed());
    QVERIFY(!decoder.feed("more"));
    QVERIFY(!decoder.finish());
}

// 200 MB of content in 3 200 chunks of 64 KiB, alternating stored and zlib,
// fed in pieces of up to 1 MB: the sink is never handed more than the piece
// that came in, and the content's MD5 comes out right. The object itself is generated
// piece by piece, so the test holds no more than a chunk of it either.
void TestBlteStream::largeObjectStreamsInBoundedMemory()
{
    constexpr int chunks = 3200;
    constexpr qsizetype chunkSize = 64 * 1024;
    QRandomGenerator random(24);
    const auto chunkContent = [](int i) {
        QByteArray data(chunkSize, Qt::Uninitialized);
        QRandomGenerator generator{quint32(i)};
        // Half random (stored), half compressible text (zlib).
        if (i % 2 == 0)
            for (char &byte : data)
                byte = char(generator.bounded(256));
        else
            for (qsizetype n = 0; n < data.size(); ++n)
                data[n] = char('a' + (n * 7 + i) % 26);
        return data;
    };
    const auto chunkBytes = [&](int i) {
        const QByteArray data = chunkContent(i);
        return i % 2 == 0 ? QByteArray(1, 'N') + data : QByteArray(1, 'Z') + zlibOf(data);
    };
    QByteArray table;
    QCryptographicHash contentHash(QCryptographicHash::Md5);
    quint64 encoded = 0;
    for (int i = 0; i < chunks; ++i) {
        const QByteArray chunk = chunkBytes(i);
        appendU32(table, quint32(chunk.size()));
        appendU32(table, quint32(chunkSize));
        const Md5 sum = md5Of(chunk);
        table.append(reinterpret_cast<const char *>(sum.data()), 16);
        contentHash.addData(chunkContent(i));
        encoded += quint64(chunk.size());
    }
    QByteArray header("BLTE");
    appendU32(header, quint32(12 + table.size()));
    header.append('\x0f');
    header.append('\0');
    header.append(static_cast<char>((chunks >> 8) & 0xff));
    header.append(static_cast<char>(chunks & 0xff));
    header += table;
    QByteArray contentKey = contentHash.result();
    Md5 ckey{};
    for (int i = 0; i < 16; ++i)
        ckey[std::size_t(i)] = quint8(contentKey.at(i));

    CountingSink sink;
    BlteStreamDecoder decoder(BlteExpected{md5Of(header), ckey, quint64(header.size()) + encoded, quint64(chunks) * chunkSize}, sink);
    QVERIFY(decoder.feed(header).ok());
    QByteArray pending;
    for (int i = 0; i < chunks; ++i) {
        pending += chunkBytes(i);
        if (pending.size() >= (1 << 20) || i + 1 == chunks) {
            // Uneven cuts, so chunk boundaries fall anywhere in a piece.
            const qsizetype cut = qsizetype(random.bounded(quint32(pending.size())));
            QVERIFY(decoder.feed(QByteArrayView(pending).first(cut)).ok());
            QVERIFY(decoder.feed(QByteArrayView(pending).sliced(cut)).ok());
            pending.clear();
        }
    }
    const auto summary = decoder.finish();
    VERIFY_OK(summary);
    QCOMPARE(sink.bytes, quint64(chunks) * chunkSize);
    QCOMPARE(summary->contentKey, ckey);
    // zlib output goes out in steps of outputStep; stored bytes go out as
    // the piece they arrived in (at most 1 MB + a chunk here), never more.
    QVERIFY2(sink.largest <= (qsizetype(1) << 20) + chunkSize, qPrintable(QString::number(sink.largest)));
    qInfo("200 MB object: %d chunks, %llu encoded bytes, largest write %lld bytes", chunks,
          static_cast<unsigned long long>(encoded), static_cast<long long>(sink.largest));
}

QTEST_GUILESS_MAIN(TestBlteStream)
#include "tst_bltestream.moc"
