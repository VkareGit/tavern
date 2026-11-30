// SPDX-License-Identifier: GPL-3.0-or-later
// The BLTE decoder, checked against the two BLTE manifests of every build
// under test (the synthetic ones of tests/synthetic and any recording,
// tests/fixtures.h) and the numbers beside them in expected.json, the
// recorded build's against the numbers an independent reader gives
// (tools/verify_fixture_formats.py prints them), and against small objects built
// here to reach each refusal: unsupported modes and table formats, every
// checksum, sizes that lie, zlib streams that are cut, overlong or followed
// by junk, and size fields chosen to make the decoder allocate too much.

#include <QtTest>

#include "blte.h"
#include "fixtures.h"
#include "md5.h"
#include "tactconfig.h"

using namespace tavern;
using tavern::test::BuildUnderTest;
using tavern::test::buildExpected;
using tavern::test::buildFileByRole;
using tavern::test::buildsUnderTest;
using tavern::test::recordedFile;

namespace {

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

void appendMd5(QByteArray &out, const Md5 &value)
{
    for (const quint8 byte : value)
        out.append(static_cast<char>(byte));
}

// A zlib stream (header, deflate data, Adler-32), as BLTE mode 'Z' holds it.
// qCompress writes the same stream after a 4-byte length of its own.
QByteArray zlibStream(const QByteArray &content, int level = 9)
{
    // qCompress gives only its length prefix for empty input; this is what
    // zlib itself writes for an empty stream.
    if (content.isEmpty())
        return QByteArray("\x78\x9c\x03\x00\x00\x00\x00\x01", 8);
    return qCompress(content, level).sliced(4);
}

struct Chunk {
    QByteArray bytes; // the mode byte and the payload
    quint32 decodedSize = 0;
    // Set to break the table's checksum on purpose.
    bool wrongChecksum = false;
};

Chunk stored(const QByteArray &content)
{
    return Chunk{QByteArray(1, 'N') + content, quint32(content.size())};
}

Chunk compressed(const QByteArray &content)
{
    return Chunk{QByteArray(1, 'Z') + zlibStream(content), quint32(content.size())};
}

// A BLTE object with a 0x0f table over `chunks`, and the expectation that
// matches it exactly.
struct Built {
    QByteArray object;
    BlteExpected expected;
};

Built build(const QList<Chunk> &chunks, quint8 format = 0x0f)
{
    QByteArray header("BLTE");
    appendU32(header, quint32(12 + 24 * chunks.size()));
    header.append(static_cast<char>(format));
    const auto count = quint32(chunks.size());
    header.append(static_cast<char>((count >> 16) & 0xff));
    header.append(static_cast<char>((count >> 8) & 0xff));
    header.append(static_cast<char>(count & 0xff));
    QByteArray body;
    for (const Chunk &chunk : chunks) {
        appendU32(header, quint32(chunk.bytes.size()));
        appendU32(header, chunk.decodedSize);
        Md5 checksum = md5Of(chunk.bytes);
        if (chunk.wrongChecksum)
            checksum[0] ^= 1;
        appendMd5(header, checksum);
        body += chunk.bytes;
    }
    Built built;
    built.object = header + body;
    built.expected.encodingKey = md5Of(header);
    return built;
}

Built headerless(char mode, const QByteArray &payload)
{
    QByteArray object("BLTE");
    appendU32(object, 0);
    object.append(mode);
    object += payload;
    Built built;
    built.object = object;
    built.expected.encodingKey = md5Of(object);
    return built;
}

QByteArray sample(qsizetype size)
{
    QByteArray data(size, Qt::Uninitialized);
    for (qsizetype i = 0; i < size; ++i)
        data[i] = static_cast<char>((i * 31 + i / 7) & 0xff);
    return data;
}

QString modesOf(const BlteObject &object)
{
    QString modes;
    for (const BlteChunk &chunk : object.chunks)
        modes.append(QLatin1Char(chunk.mode));
    return modes;
}

// A build's two BLTE manifests and the build config that names them.
struct Manifests {
    BuildConfig config;
    QByteArray encoding, install;
};

Manifests manifestsOf(const QString &directory)
{
    const auto build = parseBuildConfig(buildFileByRole(directory, QStringLiteral("build config")));
    if (!build)
        qFatal("the build config of %s does not parse: %s", qPrintable(directory), qUtf8Printable(build.error().message));
    return {*build, buildFileByRole(directory, QStringLiteral("encoding table")), buildFileByRole(directory, QStringLiteral("install manifest"))};
}

void addBuildRows()
{
    QTest::addColumn<QString>("directory");
    for (const BuildUnderTest &build : buildsUnderTest())
        QTest::newRow(qPrintable(build.name)) << build.directory;
}

BuildConfig recordedBuildConfig()
{
    const auto build = parseBuildConfig(recordedFile(QStringLiteral("db9bf1be15b694c65a3d16cf89c85b75.buildconfig")));
    if (!build)
        qFatal("the recorded build config does not parse: %s", qUtf8Printable(build.error().message));
    return *build;
}

#define VERIFY_OK(result) QVERIFY2((result).ok(), (result).ok() ? "" : qPrintable((result).error().message))

#define VERIFY_ERROR(result, errorKind, needle)                                                                   \
    do {                                                                                                         \
        const auto &verifyResult = (result);                                                                     \
        QVERIFY2(!verifyResult.ok(), "expected an error");                                                       \
        QVERIFY2(verifyResult.error().kind == (errorKind), qPrintable(verifyResult.error().message));            \
        QVERIFY2(verifyResult.error().message.contains(QLatin1String(needle)), qPrintable(verifyResult.error().message)); \
    } while (false)

} // namespace

class TestBlte : public QObject {
    Q_OBJECT

private slots:
    // Both manifests of every build decode to the bytes the build config
    // names, in the chunks expected.json lists.
    void manifestsDecode_data() { addBuildRows(); }

    void manifestsDecode()
    {
        QFETCH(QString, directory);
        const Manifests m = manifestsOf(directory);
        const QJsonObject expected = buildExpected(directory);
        const auto encoding = decodeBlte(m.encoding, BlteExpected{m.config.encoding.encodingKey, m.config.encoding.contentKey,
                                                                  m.config.encodingEncodedSize, m.config.encodingDecodedSize});
        VERIFY_OK(encoding);
        QCOMPARE(encoding->content.size(), expected.value(QLatin1String("encoding_bytes")).toInteger());
        QCOMPARE(modesOf(*encoding), expected.value(QLatin1String("encoding_blte_modes")).toString());
        QCOMPARE(encoding->headerSize, quint32(12 + 24 * encoding->chunks.size()));
        QVERIFY(encoding->content.startsWith("EN"));
        QCOMPARE(md5Of(QByteArrayView(m.encoding).first(encoding->headerSize)), m.config.encoding.encodingKey);
        const auto install = decodeBlte(m.install, BlteExpected{m.config.installEncodingKey.value(), m.config.installContentKey,
                                                                m.config.installEncodedSize, m.config.installDecodedSize});
        VERIFY_OK(install);
        QCOMPARE(install->content.size(), expected.value(QLatin1String("install_bytes")).toInteger());
        QCOMPARE(modesOf(*install), expected.value(QLatin1String("install_blte_modes")).toString());
        QVERIFY(install->content.startsWith("IN"));
        // The install manifest's first chunk is its header and tags: the
        // entries start where the second chunk does.
        QCOMPARE(qint64(install->chunks.at(0).decodedSize),
                 expected.value(QLatin1String("install")).toObject().value(QLatin1String("entries_start")).toInteger());
    }

    void recordedEncodingTable()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray object = recordedFile(QStringLiteral("6d15191971932deee40407ac0b0c0c56.encoding"));
        QCOMPARE(object.size(), 2964247);
        const BuildConfig config = recordedBuildConfig();
        const BlteExpected expected{config.encoding.encodingKey, config.encoding.contentKey, config.encodingEncodedSize,
                                    config.encodingDecodedSize};
        const auto decoded = decodeBlte(object, expected);
        VERIFY_OK(decoded);
        QCOMPARE(decoded->headerSize, 180u);
        QCOMPARE(decoded->chunks.size(), 7);
        QCOMPARE(modesOf(*decoded), QStringLiteral("NZNNNNZ"));
        QCOMPARE(decoded->content.size(), 2964085);
        QCOMPARE(toHex(md5Of(decoded->content)), QStringLiteral("885bc7a88efd9bfc5754b894576de928"));
        QVERIFY(decoded->content.startsWith("EN"));
        // The EKey covers only the header; the MD5 of the whole download is
        // something else (index.json records it).
        QCOMPARE(toHex(md5Of(object)), QStringLiteral("3739719f186a788840f82d9ce0874be0"));
        QCOMPARE(toHex(md5Of(QByteArrayView(object).first(180))), QStringLiteral("6d15191971932deee40407ac0b0c0c56"));
    }

    void recordedInstallManifest()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray object = recordedFile(QStringLiteral("5022101dc4f7e58e2593e40f0330c6dc.install"));
        QCOMPARE(object.size(), 3692543);
        const BuildConfig config = recordedBuildConfig();
        const BlteExpected expected{config.installEncodingKey.value(), config.installContentKey, config.installEncodedSize,
                                    config.installDecodedSize};
        const auto decoded = decodeBlte(object, expected);
        VERIFY_OK(decoded);
        QCOMPARE(decoded->headerSize, 60u);
        QCOMPARE(modesOf(*decoded), QStringLiteral("ZN"));
        QCOMPARE(decoded->chunks.at(0).decodedSize, 485996u);
        QCOMPARE(decoded->chunks.at(1).decodedSize, 3688047u);
        QCOMPARE(decoded->content.size(), 4174043);
        QCOMPARE(toHex(md5Of(decoded->content)), QStringLiteral("fb2177ba7265ff0a4b351d6c3956c509"));
        QVERIFY(decoded->content.startsWith("IN"));
        QCOMPARE(toHex(md5Of(object)), QStringLiteral("9cd00b863d919d7e4a94ca3c3c58cc1f"));
    }

    void objectsTampered_data() { addBuildRows(); }

    void objectsTampered()
    {
        QFETCH(QString, directory);
        const Manifests m = manifestsOf(directory);
        const QByteArray &object = m.install;
        const BuildConfig &config = m.config;
        const BlteExpected expected{config.installEncodingKey.value(), config.installContentKey, config.installEncodedSize,
                                    config.installDecodedSize};
        // A byte inside a chunk: that chunk's MD5 fails.
        QByteArray chunkByte = object;
        chunkByte[100] = static_cast<char>(chunkByte[100] ^ 0x01);
        VERIFY_ERROR(decodeBlte(chunkByte, expected), ErrorKind::Mismatch, "chunk 0 does not match");
        QByteArray secondChunk = object;
        secondChunk[object.size() - 1] = static_cast<char>(secondChunk[object.size() - 1] ^ 0x01);
        VERIFY_ERROR(decodeBlte(secondChunk, expected), ErrorKind::Mismatch, "chunk 1 does not match");
        // A byte of a checksum in the header: the header's MD5 is no longer
        // the encoding key.
        QByteArray headerByte = object;
        headerByte[40] = static_cast<char>(headerByte[40] ^ 0x01);
        VERIFY_ERROR(decodeBlte(headerByte, expected), ErrorKind::Mismatch, "not the encoding key");
        // The wrong expectations.
        BlteExpected wrongContent = expected;
        wrongContent.contentKey = config.encoding.contentKey;
        VERIFY_ERROR(decodeBlte(object, wrongContent), ErrorKind::Mismatch, "not the content key");
        BlteExpected wrongSize = expected;
        wrongSize.decodedSize = *config.installDecodedSize - 1;
        VERIFY_ERROR(decodeBlte(object, wrongSize), ErrorKind::Mismatch, qPrintable(QStringLiteral("expected %1").arg(*wrongSize.decodedSize)));
        BlteExpected wrongLength = expected;
        wrongLength.encodedSize = *config.installEncodedSize - 1;
        VERIFY_ERROR(decodeBlte(object, wrongLength), ErrorKind::Mismatch, qPrintable(QStringLiteral("expected %1").arg(*wrongLength.encodedSize)));
        // One byte short or one byte extra: the table no longer covers it.
        BlteExpected anyLength = expected;
        anyLength.encodedSize.reset();
        VERIFY_ERROR(decodeBlte(QByteArrayView(object).chopped(1), anyLength), ErrorKind::Malformed, "cover");
        VERIFY_ERROR(decodeBlte(object + 'x', anyLength), ErrorKind::Malformed, "cover");
    }

    void roundTrip()
    {
        const QByteArray a = sample(5000);
        const QByteArray b(70000, 'b');
        const Built built = build({stored(a), compressed(b), compressed(QByteArray()), stored(QByteArray())});
        BlteExpected expected = built.expected;
        expected.contentKey = md5Of(a + b);
        expected.decodedSize = quint64(a.size() + b.size());
        expected.encodedSize = quint64(built.object.size());
        const auto decoded = decodeBlte(built.object, expected);
        VERIFY_OK(decoded);
        QCOMPARE(decoded->content, a + b);
        QCOMPARE(modesOf(*decoded), QStringLiteral("NZZN"));
        QCOMPARE(decoded->headerSize, quint32(12 + 24 * 4));
    }

    void headerlessVariant()
    {
        const QByteArray content = sample(3000);
        const Built storedObject = headerless('N', content);
        const auto plain = decodeBlte(storedObject.object, storedObject.expected);
        VERIFY_OK(plain);
        QCOMPARE(plain->content, content);
        QCOMPARE(plain->headerSize, 0u);
        QCOMPARE(modesOf(*plain), QStringLiteral("N"));

        Built zipped = headerless('Z', zlibStream(content));
        zipped.expected.decodedSize = quint64(content.size());
        zipped.expected.contentKey = md5Of(content);
        const auto inflated = decodeBlte(zipped.object, zipped.expected);
        VERIFY_OK(inflated);
        QCOMPARE(inflated->content, content);
        // Without an expected size the stream decodes up to the limit.
        zipped.expected.decodedSize.reset();
        VERIFY_OK(decodeBlte(zipped.object, zipped.expected));
        BlteLimits small;
        small.maxDecodedSize = 2999;
        VERIFY_ERROR(decodeBlte(zipped.object, zipped.expected, small), ErrorKind::Mismatch, "more than its declared");

        // The encoding key covers the whole object, prefix included.
        Built tampered = headerless('N', content);
        tampered.object[20] = 'x';
        VERIFY_ERROR(decodeBlte(tampered.object, tampered.expected), ErrorKind::Mismatch, "not its encoding key");
        const Built noChunk = headerless('N', QByteArray());
        QByteArray empty = noChunk.object.first(8);
        VERIFY_ERROR(decodeBlte(empty, BlteExpected{md5Of(empty), {}, {}, {}}), ErrorKind::Malformed, "no chunk");
        const Built lz4 = headerless('4', content);
        VERIFY_ERROR(decodeBlte(lz4.object, lz4.expected), ErrorKind::Unsupported, "'4' (LZ4)");
    }

    void unsupportedModes_data()
    {
        QTest::addColumn<char>("mode");
        QTest::addColumn<QString>("name");
        QTest::newRow("E") << 'E' << QStringLiteral("'E' (encrypted)");
        QTest::newRow("F") << 'F' << QStringLiteral("'F' (nested BLTE frame)");
        QTest::newRow("4") << '4' << QStringLiteral("'4' (LZ4)");
        QTest::newRow("lowercase n") << 'n' << QStringLiteral("'n'");
        QTest::newRow("zero byte") << '\0' << QStringLiteral("0x00");
    }

    void unsupportedModes()
    {
        QFETCH(char, mode);
        QFETCH(QString, name);
        const Built built = build({stored(sample(10)), Chunk{QByteArray(1, mode) + sample(20), 20}});
        const auto decoded = decodeBlte(built.object, built.expected);
        QVERIFY(!decoded.ok());
        QCOMPARE(decoded.error().kind, ErrorKind::Unsupported);
        QVERIFY2(decoded.error().message.contains(QStringLiteral("chunk 1 uses mode ") + name), qPrintable(decoded.error().message));
    }

    void unsupportedTableFormat()
    {
        const Built built = build({stored(sample(10))}, 0x10);
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Unsupported, "format 0x10");
    }

    void malformedHeaders()
    {
        const Built good = build({stored(sample(10))});
        // Every prefix shorter than the whole object is refused.
        for (qsizetype length = 0; length < good.object.size(); ++length) {
            const auto decoded = decodeBlte(QByteArrayView(good.object).first(length), good.expected);
            QVERIFY2(!decoded.ok(), qPrintable(QString::number(length)));
        }
        QByteArray magic = good.object;
        magic[0] = 'X';
        VERIFY_ERROR(decodeBlte(magic, good.expected), ErrorKind::Malformed, "does not start with 'BLTE'");
        // Header size that does not fit the chunk count.
        QByteArray wrongHeader = good.object;
        wrongHeader[7] = static_cast<char>(wrongHeader[7] + 1);
        VERIFY_ERROR(decodeBlte(wrongHeader, good.expected), ErrorKind::Malformed, "does not fit 1 chunks");
        // An empty table.
        QByteArray noChunks("BLTE");
        appendU32(noChunks, 12);
        noChunks += QByteArray("\x0f\x00\x00\x00", 4);
        VERIFY_ERROR(decodeBlte(noChunks, good.expected), ErrorKind::Malformed, "table is empty");
        // The most chunks the field can count, in a 12-byte object.
        QByteArray manyChunks("BLTE");
        appendU32(manyChunks, quint32(12 + 24 * 0xffffff));
        manyChunks += QByteArray("\x0f\xff\xff\xff", 4);
        VERIFY_ERROR(decodeBlte(manyChunks, good.expected), ErrorKind::Malformed, "longer than the object");
        // A chunk of zero bytes, with no room for its mode.
        Built zero = build({Chunk{QByteArray(), 0}});
        VERIFY_ERROR(decodeBlte(zero.object, zero.expected), ErrorKind::Malformed, "no bytes");
    }

    void chunkChecksum()
    {
        Chunk broken = stored(sample(100));
        broken.wrongChecksum = true;
        const Built built = build({stored(sample(10)), broken});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Mismatch, "chunk 1 does not match its checksum");
    }

    void dishonestSizes()
    {
        // A stored chunk must hold exactly its declared size.
        Chunk shortStored = stored(sample(100));
        shortStored.decodedSize = 101;
        Built built = build({shortStored});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "declares 101 bytes but holds 100");

        // A zlib chunk declaring fewer bytes than its stream holds, and more.
        Chunk under = compressed(sample(1000));
        under.decodedSize = 999;
        built = build({under});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Mismatch, "more than its declared 999");
        Chunk over = compressed(sample(1000));
        over.decodedSize = 1001;
        built = build({over});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Mismatch, "decodes to 1000 bytes, declared 1001");

        // Hostile size fields on a 30-byte chunk, both refused before
        // anything is allocated: 4 GiB - 1 is over the limit, and 100 MB is
        // under it but more than zlib can expand 30 bytes into.
        Chunk huge = compressed(sample(10));
        huge.decodedSize = 0xffffffffu;
        built = build({huge});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::TooLarge, "more than the limit");
        huge.decodedSize = 100'000'000u;
        built = build({huge});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "more than zlib can produce");

        // Many chunks that together declare more than the limit.
        const QByteArray block = sample(1 << 20);
        QList<Chunk> big;
        for (int i = 0; i < 3; ++i)
            big.append(compressed(block));
        built = build(big);
        BlteLimits limits;
        limits.maxDecodedSize = 2 << 20;
        VERIFY_ERROR(decodeBlte(built.object, built.expected, limits), ErrorKind::TooLarge, "more than the limit");
        limits.maxDecodedSize = 3 << 20;
        VERIFY_OK(decodeBlte(built.object, built.expected, limits));
    }

    void brokenZlibStreams()
    {
        const QByteArray content = sample(4000);
        const QByteArray stream = zlibStream(content);

        // Cut before the Adler-32 trailer, with the right declared size.
        Built built = build({Chunk{QByteArray(1, 'Z') + stream.chopped(2), quint32(content.size())}});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "trailer");
        // Cut in the middle of the data.
        built = build({Chunk{QByteArray(1, 'Z') + stream.first(stream.size() / 2), quint32(content.size())}});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "cut short");
        // Junk after the end of the stream.
        built = build({Chunk{QByteArray(1, 'Z') + stream + "junk", quint32(content.size())}});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "4 bytes follow");
        // A wrong Adler-32.
        QByteArray badAdler = stream;
        badAdler[badAdler.size() - 1] = static_cast<char>(badAdler[badAdler.size() - 1] ^ 0x01);
        built = build({Chunk{QByteArray(1, 'Z') + badAdler, quint32(content.size())}});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "corrupt zlib stream");
        // Raw deflate without the zlib header.
        built = build({Chunk{QByteArray(1, 'Z') + stream.sliced(2), quint32(content.size())}});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "corrupt zlib stream");
        // An empty zlib chunk (only the mode byte).
        built = build({Chunk{QByteArray(1, 'Z'), 0}});
        VERIFY_ERROR(decodeBlte(built.object, built.expected), ErrorKind::Malformed, "");
    }

    // Every build's encoding table cut at many lengths and with bytes changed
    // in its header: always an error, never a crash.
    void truncations_data() { addBuildRows(); }

    void truncations()
    {
        QFETCH(QString, directory);
        const Manifests m = manifestsOf(directory);
        const QByteArray &object = m.encoding;
        const BlteExpected expected{m.config.encoding.encodingKey, {}, {}, {}};
        const qsizetype header = qsizetype(12 + 24 * quint8(object.at(11)));
        for (qsizetype length = 0; length < 400; ++length)
            QVERIFY(!decodeBlte(QByteArrayView(object).first(length), expected).ok());
        for (qsizetype length = 400; length < object.size(); length += std::max<qsizetype>(1, object.size() / 31))
            QVERIFY(!decodeBlte(QByteArrayView(object).first(length), expected).ok());
        for (qsizetype i = 0; i < header; ++i) {
            QByteArray copy = object;
            copy[i] = static_cast<char>(copy[i] ^ 0x80);
            QVERIFY(!decodeBlte(copy, expected).ok());
        }
    }
};

QTEST_GUILESS_MAIN(TestBlte)
#include "tst_blte.moc"
