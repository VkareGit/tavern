// SPDX-License-Identifier: GPL-3.0-or-later
// The archive index parser, checked against the indexes of every build
// under test (tests/fixtures.h: the synthetic builds and any recording) and
// the numbers in its expected.json, the three recorded indexes against the
// numbers an independent reader gives (tools/verify_fixture_formats.py
// prints "INDEX blocks=7 entries=1056
// TOC=137c8973f5d6528c footer=fac976710efe7907"), against small indexes
// built here to reach each refusal, and end to end, offline: from a path in
// the install manifest to its content key, its encoding key, the archive
// index entry or the loose object, the recorded bytes, the BLTE decoder and
// the MD5 of the result, which must be the content key again.
//
// The loose-object index (fileindex.h, the CDN config's file-index) shares
// the layout with a zero-byte offset field; it is built here the same way
// and refused at each check, and the synthetic build's is read whole. Its
// real bytes are not recorded: with
// TAVERN_LOOSE_INDEX naming the fetched file (the CDN config's file-index
// key, fetched from data/ as src/engine/cdnurl.h builds the URL), the
// test also reads Blizzard's and checks it against its measured numbers and
// against the recording (its loose object listed with its size, no
// recorded archive member listed).

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

#include <algorithm>
#include <functional>

#include "archiveindex.h"
#include "blte.h"
#include "cdnurl.h"
#include "encodingtable.h"
#include "fileindex.h"
#include "fixtures.h"
#include "installmanifest.h"
#include "md5.h"
#include "syntheticgame.h"
#include "tactconfig.h"
#include "tactsource.h"

using namespace tavern;
using tavern::test::BuildUnderTest;
using tavern::test::buildExpected;
using tavern::test::buildFile;
using tavern::test::buildFileByRole;
using tavern::test::buildRecords;
using tavern::test::buildsUnderTest;
using tavern::test::recordedDirectory;
using tavern::test::recordedFile;

namespace {

#define VERIFY_OK(result) QVERIFY2((result).ok(), (result).ok() ? "" : qPrintable((result).error().message))

#define VERIFY_ERROR(result, errorKind, needle)                                                                   \
    do {                                                                                                         \
        const auto &verifyResult = (result);                                                                     \
        QVERIFY2(!verifyResult.ok(), "expected an error");                                                       \
        QVERIFY2(verifyResult.error().kind == (errorKind), qPrintable(verifyResult.error().message));            \
        QVERIFY2(verifyResult.error().message.contains(QLatin1String(needle)), qPrintable(verifyResult.error().message)); \
    } while (false)

Md5 key(const char *hex)
{
    const auto parsed = md5FromHex(QString::fromLatin1(hex));
    if (!parsed)
        qFatal("bad key in test: %s", hex);
    return *parsed;
}

QString hex8(const std::array<quint8, 8> &hash)
{
    Md5 padded{};
    std::copy(hash.begin(), hash.end(), padded.begin());
    return toHex(padded).left(16);
}

Md5 numbered(int n)
{
    Md5 k{};
    k.fill(0x33);
    k[0] = static_cast<quint8>((n >> 8) & 0xff);
    k[1] = static_cast<quint8>(n & 0xff);
    return k;
}

// Any width, also the ones the parser refuses (0, 9): bytes above the
// eighth are zero.
void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int byte = width - 1; byte >= 0; --byte)
        out.append(byte >= 8 ? '\0' : static_cast<char>((value >> (8 * byte)) & 0xff));
}

void appendKey(QByteArray &out, const Md5 &k)
{
    out.append(reinterpret_cast<const char *>(k.data()), qsizetype(k.size()));
}

struct Entry {
    Md5 key;
    quint64 size = 0;
    quint64 offset = 0;
};

// A synthetic index, with a hook at each stage to break it on purpose. The
// archive name is always the MD5 of the footer as written, so a test
// reaches the check it is about instead of failing at the name.
struct IndexSpec {
    QList<QList<Entry>> blocks;
    quint8 blockKiB = 1;
    quint8 offsetBytes = 4;
    quint8 sizeBytes = 4;
    quint8 keyBytes = 16;
    quint8 hashBytes = 8;
    quint8 version = 1;
    quint8 reserved = 0;
    std::optional<quint32> count;
    std::function<void(QList<QByteArray> &)> editBlocks;
    std::function<void(QByteArray &)> editToc;
    bool breakTocHash = false;
    bool breakFooterHash = false;
};

struct BuiltIndex {
    QByteArray bytes;
    Md5 name{};
};

BuiltIndex buildIndex(const IndexSpec &spec)
{
    const qsizetype blockSize = qsizetype(spec.blockKiB) * 1024;
    QList<QByteArray> blocks;
    quint32 total = 0;
    for (const QList<Entry> &entries : spec.blocks) {
        QByteArray block;
        for (const Entry &entry : entries) {
            appendKey(block, entry.key);
            appendBe(block, entry.size, spec.sizeBytes);
            appendBe(block, entry.offset, spec.offsetBytes);
            ++total;
        }
        block.append(QByteArray(blockSize - block.size(), '\0'));
        blocks.append(block);
    }
    if (spec.editBlocks)
        spec.editBlocks(blocks);
    QByteArray toc;
    for (const QList<Entry> &entries : spec.blocks)
        appendKey(toc, entries.isEmpty() ? Md5{} : entries.last().key);
    for (const QByteArray &block : blocks)
        toc += QByteArray(reinterpret_cast<const char *>(md5Of(block).data()), 8);
    if (spec.editToc)
        spec.editToc(toc);

    QByteArray footer(reinterpret_cast<const char *>(md5Of(toc).data()), 8);
    if (spec.breakTocHash)
        footer[0] = static_cast<char>(footer.at(0) ^ 1);
    footer.append(static_cast<char>(spec.version));
    footer.append(static_cast<char>(spec.reserved));
    footer.append('\0');
    footer.append(static_cast<char>(spec.blockKiB));
    footer.append(static_cast<char>(spec.offsetBytes));
    footer.append(static_cast<char>(spec.sizeBytes));
    footer.append(static_cast<char>(spec.keyBytes));
    footer.append(static_cast<char>(spec.hashBytes));
    const quint32 count = spec.count.value_or(total);
    for (int i = 0; i < 4; ++i)
        footer.append(static_cast<char>((count >> (8 * i)) & 0xff));
    QByteArray checked = footer.sliced(8) + QByteArray(8, '\0');
    QByteArray footerHash(reinterpret_cast<const char *>(md5Of(checked).data()), 8);
    if (spec.breakFooterHash)
        footerHash[7] = static_cast<char>(footerHash.at(7) ^ 1);
    footer += footerHash;

    BuiltIndex built;
    for (const QByteArray &block : blocks)
        built.bytes += block;
    built.bytes += toc + footer;
    built.name = md5Of(footer);
    return built;
}

IndexSpec sampleSpec()
{
    IndexSpec spec;
    // 1 KiB blocks hold 42 entries of 24 bytes; three blocks, the last one
    // part full.
    QList<Entry> first;
    QList<Entry> second;
    QList<Entry> third;
    for (int n = 1; n <= 42; ++n)
        first.append(Entry{numbered(n), quint64(n) * 10, quint64(n) * 1000});
    for (int n = 43; n <= 84; ++n)
        second.append(Entry{numbered(n), quint64(n) * 10, quint64(n) * 1000});
    for (int n = 85; n <= 90; ++n)
        third.append(Entry{numbered(n), quint64(n) * 10, quint64(n) * 1000});
    spec.blocks = {first, second, third};
    return spec;
}

Result<ArchiveIndex> parseBuilt(const IndexSpec &spec)
{
    const BuiltIndex built = buildIndex(spec);
    return parseArchiveIndex(built.bytes, built.name);
}

IndexSpec looseSpec()
{
    IndexSpec spec;
    spec.offsetBytes = 0;
    // 1 KiB blocks hold 51 entries of 20 bytes and 4 bytes of padding;
    // three blocks, the last one part full.
    QList<Entry> first;
    QList<Entry> second;
    QList<Entry> third;
    for (int n = 1; n <= 51; ++n)
        first.append(Entry{numbered(n), quint64(n) * 70000, 0});
    for (int n = 52; n <= 102; ++n)
        second.append(Entry{numbered(n), quint64(n) * 70000, 0});
    for (int n = 103; n <= 110; ++n)
        third.append(Entry{numbered(n), quint64(n) * 70000, 0});
    spec.blocks = {first, second, third};
    return spec;
}

Result<FileIndex> parseLoose(const IndexSpec &spec)
{
    const BuiltIndex built = buildIndex(spec);
    return parseFileIndex(built.bytes, built.name);
}

Result<ArchiveIndex> recordedIndex(const char *name)
{
    return parseArchiveIndex(recordedFile(QString::fromLatin1(name) + QStringLiteral(".index")), key(name));
}

// What a build's own tables say about it.
struct Build {
    BuildConfig build;
    CdnConfig cdn;
    QString host;
    QString path;
    QByteArray encodingBytes;
    QByteArray manifestBytes;
};

Build buildTables(const QString &directory)
{
    Build out;
    const auto build = parseBuildConfig(buildFileByRole(directory, QStringLiteral("build config")));
    const auto cdn = parseCdnConfig(buildFileByRole(directory, QStringLiteral("CDN config")));
    if (!build || !cdn)
        qFatal("the configs of %s do not parse", qPrintable(directory));
    out.build = *build;
    out.cdn = *cdn;
    const QJsonObject index = QJsonDocument::fromJson(buildFile(directory, QStringLiteral("index.json"))).object();
    out.host = index.value(QLatin1String("cdn_host")).toString();
    out.path = index.value(QLatin1String("cdn_path")).toString();
    const auto encoding = decodeBlte(buildFileByRole(directory, QStringLiteral("encoding table")),
                                     BlteExpected{build->encoding.encodingKey, build->encoding.contentKey,
                                                  build->encodingEncodedSize, build->encodingDecodedSize});
    const auto manifest = decodeBlte(buildFileByRole(directory, QStringLiteral("install manifest")),
                                     BlteExpected{*build->installEncodingKey, build->installContentKey,
                                                  build->installEncodedSize, build->installDecodedSize});
    if (!encoding || !manifest)
        qFatal("the encoding table or install manifest of %s does not decode", qPrintable(directory));
    out.encodingBytes = encoding->content;
    out.manifestBytes = manifest->content;
    return out;
}

void addBuildRows()
{
    QTest::addColumn<QString>("directory");
    for (const BuildUnderTest &build : buildsUnderTest())
        QTest::newRow(qPrintable(build.name)) << build.directory;
}

} // namespace

class TestArchiveIndex : public QObject {
    Q_OBJECT

private slots:
    // Every index a build's recording holds, against its expected.json:
    // the layout, the first and last entries, a lookup for every entry, and
    // for the first archive how many of its keys the build's encoding table
    // lists.
    void everyBuildsIndexes_data() { addBuildRows(); }

    void everyBuildsIndexes()
    {
        QFETCH(QString, directory);
        const QJsonObject indexes = buildExpected(directory).value(QLatin1String("archive_indexes")).toObject();
        QVERIFY(!indexes.isEmpty());
        const auto encoding = parseEncodingTable(buildTables(directory).encodingBytes);
        VERIFY_OK(encoding);
        for (auto it = indexes.begin(); it != indexes.end(); ++it) {
            const QJsonObject numbers = it.value().toObject();
            const QByteArray data = buildFile(directory, it.key());
            QCOMPARE(data.size(), numbers.value(QLatin1String("bytes")).toInteger());
            const auto index = parseArchiveIndex(data, key(qPrintable(it.key().left(32))));
            VERIFY_OK(index);
            QCOMPARE(qint64(index->blockCount()), numbers.value(QLatin1String("blocks")).toInteger());
            QCOMPARE(qint64(index->entries().size()), numbers.value(QLatin1String("entries")).toInteger());
            QCOMPARE(hex8(index->footer().tocHash), numbers.value(QLatin1String("toc_checksum")).toString());
            QCOMPARE(hex8(index->footer().footerHash), numbers.value(QLatin1String("footer_checksum")).toString());
            const QJsonArray first = numbers.value(QLatin1String("first")).toArray();
            const QJsonArray last = numbers.value(QLatin1String("last")).toArray();
            QCOMPARE(toHex(index->entries().first().encodingKey), first.at(0).toString());
            QCOMPARE(qint64(index->entries().first().size), first.at(1).toInteger());
            QCOMPARE(qint64(index->entries().first().offset), first.at(2).toInteger());
            QCOMPARE(toHex(index->entries().last().encodingKey), last.at(0).toString());
            QCOMPARE(qint64(index->entries().last().size), last.at(1).toInteger());
            QCOMPARE(qint64(index->entries().last().offset), last.at(2).toInteger());
            for (const ArchiveIndexEntry &entry : index->entries()) {
                const auto found = index->find(entry.encodingKey);
                QVERIFY(found.has_value());
                QCOMPARE(found->size, entry.size);
                QCOMPARE(found->offset, entry.offset);
            }
            QVERIFY(!index->find(key("00000000000000000000000000000000")).has_value());
            QVERIFY(!index->find(key("ffffffffffffffffffffffffffffffff")).has_value());
            if (numbers.contains(QLatin1String("keys_in_encoding_table"))) {
                qsizetype inBuild = 0;
                for (const ArchiveIndexEntry &entry : index->entries())
                    inBuild += encoding->findEncoded(entry.encodingKey).has_value();
                QCOMPARE(qint64(inBuild), numbers.value(QLatin1String("keys_in_encoding_table")).toInteger());
            }
        }
    }

    // The measured numbers for the first archive of the CDN config.
    void recordedFirstIndex()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray data = recordedFile(QStringLiteral("01a1eb34da1545335a6de51713f60a47.index"));
        QCOMPARE(data.size(), 28868);
        const auto index = recordedIndex("01a1eb34da1545335a6de51713f60a47");
        VERIFY_OK(index);
        QCOMPARE(index->blockCount(), 7);
        QCOMPARE(index->blockEntryCounts(), (QList<qsizetype>{170, 170, 170, 170, 170, 170, 36}));
        QCOMPARE(index->entries().size(), 1056);
        const ArchiveIndexFooter &footer = index->footer();
        QCOMPARE(footer.version, quint8(1));
        QCOMPARE(footer.blockSizeKiB, quint8(4));
        QCOMPARE(footer.offsetBytes, quint8(4));
        QCOMPARE(footer.sizeBytes, quint8(4));
        QCOMPARE(footer.keyBytes, quint8(16));
        QCOMPARE(footer.hashBytes, quint8(8));
        QCOMPARE(footer.entryCount, 1056u);
        QCOMPARE(hex8(footer.tocHash), QStringLiteral("137c8973f5d6528c"));
        QCOMPARE(hex8(footer.footerHash), QStringLiteral("fac976710efe7907"));
        // The measured layout: 7 blocks, the TOC from 28 672, the
        // footer from 28 840; the block checksums it names.
        QCOMPARE(7 * 4096 + 7 * 24 + 28, data.size());
        QCOMPARE(toHex(md5Of(QByteArrayView(data).first(4096))).left(16), QStringLiteral("fcf70e9d34c9e891"));
        QCOMPARE(toHex(md5Of(QByteArrayView(data).sliced(6 * 4096, 4096))).left(16), QStringLiteral("f43517d7cc92af3d"));
        QCOMPARE(toHex(md5Of(QByteArrayView(data).sliced(28672, 168))).left(16), QStringLiteral("137c8973f5d6528c"));

        const ArchiveIndexEntry first = index->entries().first();
        QCOMPARE(toHex(first.encodingKey), QStringLiteral("0034e0ff2f918568f7ca8fe32732939d"));
        QCOMPARE(first.size, 55204u);
        QCOMPARE(first.offset, 165445187u);
        const ArchiveIndexEntry last = index->entries().last();
        QCOMPARE(toHex(last.encodingKey), QStringLiteral("ffdaa09398f40a3ba253fe5a0d70ef85"));
        QCOMPARE(last.size, 96900u);
        QCOMPARE(last.offset, 107146942u);

        // Acceptance criterion 2: a lookup gives offset and size, for every
        // entry, and nothing for a key the archive does not hold.
        for (const ArchiveIndexEntry &entry : index->entries()) {
            const auto found = index->find(entry.encodingKey);
            QVERIFY(found.has_value());
            QCOMPARE(found->size, entry.size);
            QCOMPARE(found->offset, entry.offset);
        }
        QVERIFY(!index->find(key("00000000000000000000000000000000")).has_value());
        QVERIFY(!index->find(key("ffffffffffffffffffffffffffffffff")).has_value());
        QVERIFY(!index->find(key("0034e0ff2f918568f7ca8fe32732939e")).has_value());

        // As measured, none of its keys belongs to this build.
        const Build tables = buildTables(recordedDirectory());
        const auto encoding = parseEncodingTable(tables.encodingBytes);
        VERIFY_OK(encoding);
        qsizetype inBuild = 0;
        for (const ArchiveIndexEntry &entry : index->entries())
            inBuild += encoding->findEncoded(entry.encodingKey).has_value();
        QCOMPARE(inBuild, 0);
    }

    void recordedSelectedIndexes()
    {
        TAVERN_REQUIRE_RECORDING();
        const auto z = recordedIndex("839fbe893e28e1e82cd1b8f22b45821c");
        VERIFY_OK(z);
        const auto pkgInfo = z->find(key("eed2d3c5f9831e604fa1a8d8b9526bcd"));
        QVERIFY(pkgInfo.has_value());
        QCOMPARE(pkgInfo->offset, 268435388u);
        QCOMPARE(pkgInfo->size, 51u);
        const auto n = recordedIndex("76ac32f6a96482834d4b2e5e55a117cd");
        VERIFY_OK(n);
        const auto texture = n->find(key("c50a8ea04c06e9bafa2e1fa7a6c5d108"));
        QVERIFY(texture.has_value());
        QCOMPARE(texture->offset, 233686156u);
        QCOMPARE(texture->size, 2156u);
        // The same file is not a valid index under another name.
        VERIFY_ERROR(parseArchiveIndex(recordedFile(QStringLiteral("76ac32f6a96482834d4b2e5e55a117cd.index")),
                                       key("839fbe893e28e1e82cd1b8f22b45821c")),
                     ErrorKind::Mismatch, "is not the archive's name");
    }

    // index.json describes each recorded object of a selected file; its
    // URLs are what the engine builds for the same keys, and its ranges are
    // what the parsed index says.
    void objectsMatchIndexJson_data() { addBuildRows(); }

    void objectsMatchIndexJson()
    {
        QFETCH(QString, directory);
        const Build tables = buildTables(directory);
        int ranges = 0;
        int loose = 0;
        int indexes = 0;
        for (const QJsonObject &record : buildRecords(directory)) {
            const QString role = record.value(QLatin1String("role")).toString();
            const QString file = record.value(QLatin1String("file")).toString();
            const QString url = record.value(QLatin1String("url")).toString();
            if (role == QLatin1String("selected archive index")) {
                ++indexes;
                const auto archive = md5FromHex(file.left(32));
                QVERIFY(archive.has_value());
                QCOMPARE(*archiveIndexUrl(tables.host, tables.path, *archive), url);
                const auto parsed = parseArchiveIndex(buildFile(directory, file), *archive);
                VERIFY_OK(parsed);
                QVERIFY(parsed->find(*md5FromHex(record.value(QLatin1String("encoding_key")).toString())).has_value());
            } else if (role == QLatin1String("selected archive range")) {
                ++ranges;
                const auto archive = md5FromHex(file.left(32));
                QVERIFY(archive.has_value());
                QCOMPARE(*dataUrl(tables.host, tables.path, *archive), url);
                const auto parsed = parseArchiveIndex(buildFile(directory, file.left(32) + QStringLiteral(".index")), *archive);
                VERIFY_OK(parsed);
                const auto entry = parsed->find(*md5FromHex(record.value(QLatin1String("encoding_key")).toString()));
                QVERIFY(entry.has_value());
                const QString span = QStringLiteral("%1-%2").arg(entry->offset).arg(entry->offset + entry->size - 1);
                QCOMPARE(record.value(QLatin1String("range")).toString(), QStringLiteral("bytes=") + span);
                QVERIFY(record.value(QLatin1String("content_range")).toString().startsWith(QStringLiteral("bytes ") + span + u'/'));
                QCOMPARE(file, file.left(32) + u'.' + span + QStringLiteral(".range"));
                QCOMPARE(record.value(QLatin1String("size")).toInteger(), qint64(entry->size));
            } else if (role == QLatin1String("selected loose object")) {
                ++loose;
                const auto encodingKey = md5FromHex(file.left(32));
                QVERIFY(encodingKey.has_value());
                QCOMPARE(*dataUrl(tables.host, tables.path, *encodingKey), url);
            }
        }
        // One archive member per ESpec the selected files use, with its
        // archive's index, and one loose object (expected.json lists them).
        const QStringList objects = buildExpected(directory).value(QLatin1String("objects")).toObject().keys();
        QCOMPARE(qsizetype(ranges), objects.filter(QStringLiteral(".range")).size());
        QCOMPARE(indexes, ranges);
        QCOMPARE(loose, 1);
        QVERIFY(ranges >= 2);
    }

    // The offline chain: path -> content key -> encoding key -> archive
    // index entry (or loose object) -> recorded bytes -> BLTE -> MD5. The
    // files are the ones bin/record-fixtures chooses (expected.json lists
    // them): the smallest selected file of each encoding spec stored in an
    // archive, and the smallest selected file stored loose.
    void pathToContentOffline_data()
    {
        QTest::addColumn<QString>("directory");
        QTest::addColumn<QString>("path");
        QTest::addColumn<bool>("inArchive");
        QTest::addColumn<QString>("modes");
        for (const BuildUnderTest &build : buildsUnderTest()) {
            const QJsonObject objects = buildExpected(build.directory).value(QLatin1String("objects")).toObject();
            for (auto it = objects.begin(); it != objects.end(); ++it) {
                const QJsonObject object = it.value().toObject();
                const bool inArchive = it.key().endsWith(QLatin1String(".range"));
                QTest::newRow(qPrintable(QStringLiteral("%1, %2, %3").arg(build.name, inArchive ? QStringLiteral("archive") : QStringLiteral("loose"),
                                                                          object.value(QLatin1String("espec")).toString())))
                    << build.directory << object.value(QLatin1String("for_path")).toString() << inArchive
                    << object.value(QLatin1String("blte_modes")).toString();
            }
        }
    }

    void pathToContentOffline()
    {
        QFETCH(QString, directory);
        QFETCH(QString, path);
        QFETCH(bool, inArchive);
        QFETCH(QString, modes);
        const Build tables = buildTables(directory);
        const auto encoding = parseEncodingTable(tables.encodingBytes);
        const auto manifest = parseInstallManifest(tables.manifestBytes);
        VERIFY_OK(encoding);
        VERIFY_OK(manifest);

        // The path, among the selected entries.
        const auto selected = manifest->select({QStringLiteral("OSX"), QStringLiteral("enUS"), QStringLiteral("Production")});
        VERIFY_OK(selected);
        const InstallEntry *entry = nullptr;
        for (const qsizetype i : *selected) {
            if (manifest->entries().at(i).path == path)
                entry = &manifest->entries().at(i);
        }
        QVERIFY2(entry, qPrintable(path));

        // Content key -> encoding key and encoded size.
        const auto content = encoding->findContent(entry->contentKey);
        QVERIFY(content.has_value());
        QCOMPARE(content->contentSize, quint64(entry->size));
        const Md5 encodingKey = content->encodingKeys.front();
        const auto object = encoding->findEncoded(encodingKey);
        QVERIFY(object.has_value());

        // Encoding key -> the recorded bytes, through the indexes of the
        // archives the CDN config lists and the recording holds.
        RecordedSource source(directory);
        QByteArray bytes;
        int indexesRead = 0;
        for (const Md5 &archive : tables.cdn.archives) {
            const auto data = source.object(TactObject::ArchiveIndex, archive);
            if (!data)
                continue;
            ++indexesRead;
            const auto index = parseArchiveIndex(*data, archive);
            VERIFY_OK(index);
            const auto found = index->find(encodingKey);
            if (!found)
                continue;
            QCOMPARE(found->size, object->encodedSize);
            const auto range = source.archiveRange(archive, found->offset, found->size);
            VERIFY_OK(range);
            bytes = *range;
        }
        QCOMPARE(qsizetype(indexesRead), buildExpected(directory).value(QLatin1String("archive_indexes")).toObject().size());
        if (!inArchive) {
            QVERIFY(bytes.isEmpty());
            const auto loose = source.object(TactObject::LooseObject, encodingKey);
            VERIFY_OK(loose);
            bytes = *loose;
        }
        QVERIFY(!bytes.isEmpty());

        // The bytes -> the file, checked by both keys and both sizes.
        const auto decoded = decodeBlte(bytes, BlteExpected{encodingKey, entry->contentKey, object->encodedSize, entry->size});
        VERIFY_OK(decoded);
        QCOMPARE(md5Of(decoded->content), entry->contentKey);
        QCOMPARE(decoded->content.size(), qsizetype(entry->size));
        QString actualModes;
        for (const BlteChunk &chunk : decoded->chunks)
            actualModes.append(QLatin1Char(chunk.mode));
        QCOMPARE(actualModes, modes);
        if (path.endsWith(QLatin1String("PkgInfo")))
            QCOMPARE(decoded->content, QByteArray("APPL????"));
    }

    void recordedSourceRefusals()
    {
        // A recorded range of the synthetic build, asked for one byte short.
        const QString directory = tavern::test::standardRecording();
        QString file;
        for (const QJsonObject &record : buildRecords(directory))
            if (record.value(QLatin1String("role")).toString() == QLatin1String("selected archive range"))
                file = record.value(QLatin1String("file")).toString();
        QVERIFY(!file.isEmpty());
        const Md5 archive = key(qPrintable(file.left(32)));
        const QStringList span = file.sliced(33).chopped(6).split(u'-');
        const quint64 first = span.at(0).toULongLong(), last = span.at(1).toULongLong();
        RecordedSource source(directory);
        VERIFY_OK(source.archiveRange(archive, first, last - first + 1));
        VERIFY_ERROR(source.archiveRange(archive, first, last - first), ErrorKind::NotFound, "is not in");
        VERIFY_ERROR(source.archiveRange(archive, 0, 0), ErrorKind::Malformed, "is not a range");
        VERIFY_ERROR(source.archiveRange(archive, ~quint64(0), 2), ErrorKind::Malformed, "is not a range");
        VERIFY_ERROR(source.object(TactObject::LooseObject, archive), ErrorKind::NotFound, "is not in");
        VERIFY_ERROR(source.patchTable(u"../versions"), ErrorKind::NotFound, "no patch-service table");
        RecordedSource nowhere(QStringLiteral("/nonexistent/tavern"));
        VERIFY_ERROR(nowhere.patchTable(u"versions"), ErrorKind::NotFound, "is not in");
    }

    void sampleIndex()
    {
        const auto index = parseBuilt(sampleSpec());
        VERIFY_OK(index);
        QCOMPARE(index->blockEntryCounts(), (QList<qsizetype>{42, 42, 6}));
        for (int n = 1; n <= 90; ++n) {
            const auto found = index->find(numbered(n));
            QVERIFY(found.has_value());
            QCOMPARE(found->size, quint64(n) * 10);
            QCOMPARE(found->offset, quint64(n) * 1000);
        }
        QVERIFY(!index->find(numbered(0)).has_value());
        QVERIFY(!index->find(numbered(91)).has_value());

        // Other field widths: 5-byte offsets and 2-byte sizes, 8 and 8.
        IndexSpec wide = sampleSpec();
        wide.offsetBytes = 5;
        wide.sizeBytes = 2;
        wide.blocks = {{Entry{numbered(1), 65535, quint64(1) << 39}}};
        const auto wideIndex = parseBuilt(wide);
        VERIFY_OK(wideIndex);
        QCOMPARE(wideIndex->entries().first().offset, quint64(1) << 39);
        QCOMPARE(wideIndex->entries().first().size, 65535u);
        IndexSpec widest = sampleSpec();
        widest.offsetBytes = 8;
        widest.sizeBytes = 8;
        widest.blocks = {{Entry{numbered(1), 1, ~quint64(0) - 1}}};
        VERIFY_OK(parseBuilt(widest));
    }

    void footerRefusals()
    {
        const BuiltIndex good = buildIndex(sampleSpec());
        VERIFY_ERROR(parseArchiveIndex(QByteArray(27, '\0'), Md5{}), ErrorKind::Malformed, "shorter than its footer");
        VERIFY_ERROR(parseArchiveIndex(good.bytes, numbered(7)), ErrorKind::Mismatch, "is not the archive's name");

        IndexSpec footerHash = sampleSpec();
        footerHash.breakFooterHash = true;
        VERIFY_ERROR(parseBuilt(footerHash), ErrorKind::Mismatch, "footer's checksum");
        IndexSpec version = sampleSpec();
        version.version = 2;
        VERIFY_ERROR(parseBuilt(version), ErrorKind::Unsupported, "version 2");
        IndexSpec reserved = sampleSpec();
        reserved.reserved = 1;
        VERIFY_ERROR(parseBuilt(reserved), ErrorKind::Unsupported, "reserved");
        IndexSpec keys = sampleSpec();
        keys.keyBytes = 9;
        VERIFY_ERROR(parseBuilt(keys), ErrorKind::Unsupported, "9-byte keys");
        IndexSpec hashes = sampleSpec();
        hashes.hashBytes = 16;
        VERIFY_ERROR(parseBuilt(hashes), ErrorKind::Unsupported, "16-byte hashes");
        IndexSpec looseIndex = sampleSpec();
        looseIndex.offsetBytes = 0;
        VERIFY_ERROR(parseBuilt(looseIndex), ErrorKind::Unsupported, "loose-object index");
        IndexSpec offsets = sampleSpec();
        offsets.offsetBytes = 9;
        VERIFY_ERROR(parseBuilt(offsets), ErrorKind::Unsupported, "9-byte offsets");
        IndexSpec sizes = sampleSpec();
        sizes.sizeBytes = 0;
        VERIFY_ERROR(parseBuilt(sizes), ErrorKind::Unsupported, "0-byte sizes");
        IndexSpec blockSize = sampleSpec();
        blockSize.blockKiB = 0;
        blockSize.blocks = {};
        VERIFY_ERROR(parseBuilt(blockSize), ErrorKind::Malformed, "block size is zero");

        // The body is not whole blocks, or there are none.
        QByteArray extra = good.bytes;
        extra.prepend('\0');
        VERIFY_ERROR(parseArchiveIndex(extra, good.name), ErrorKind::Malformed, "are not whole");
        IndexSpec none = sampleSpec();
        none.blocks = {};
        VERIFY_ERROR(parseBuilt(none), ErrorKind::Malformed, "0 bytes before the footer");
    }

    void bodyRefusals()
    {
        IndexSpec toc = sampleSpec();
        toc.breakTocHash = true;
        VERIFY_ERROR(parseBuilt(toc), ErrorKind::Mismatch, "TOC's checksum");
        IndexSpec block = sampleSpec();
        block.editToc = [](QByteArray &bytes) { bytes[3 * 16 + 8] = static_cast<char>(bytes.at(3 * 16 + 8) ^ 1); };
        VERIFY_ERROR(parseBuilt(block), ErrorKind::Mismatch, "block 1 does not match its checksum");
        IndexSpec lastKey = sampleSpec();
        lastKey.editToc = [](QByteArray &bytes) { bytes[16 + 15] = 0; };
        VERIFY_ERROR(parseBuilt(lastKey), ErrorKind::Mismatch, "block 1 ends with");

        IndexSpec order = sampleSpec();
        std::swap(order.blocks[0][3], order.blocks[0][4]);
        VERIFY_ERROR(parseBuilt(order), ErrorKind::Malformed, "block 0: key");
        IndexSpec acrossBlocks = sampleSpec();
        acrossBlocks.blocks[1].first().key = numbered(42);
        VERIFY_ERROR(parseBuilt(acrossBlocks), ErrorKind::Malformed, "block 1: key");
        IndexSpec zeroSize = sampleSpec();
        zeroSize.blocks[2][1].size = 0;
        VERIFY_ERROR(parseBuilt(zeroSize), ErrorKind::Malformed, "has size zero");
        IndexSpec overflow = sampleSpec();
        overflow.offsetBytes = 8;
        overflow.sizeBytes = 8;
        overflow.blocks = {{Entry{numbered(1), 2, ~quint64(0)}}};
        VERIFY_ERROR(parseBuilt(overflow), ErrorKind::Malformed, "ends past 2^64");
        IndexSpec padding = sampleSpec();
        padding.editBlocks = [](QList<QByteArray> &blocks) { blocks[2][1023] = 1; };
        VERIFY_ERROR(parseBuilt(padding), ErrorKind::Malformed, "block 2 has non-zero bytes");
        IndexSpec afterZeroKey = sampleSpec();
        afterZeroKey.editBlocks = [](QList<QByteArray> &blocks) { blocks[2][6 * 24 + 20] = 1; };
        VERIFY_ERROR(parseBuilt(afterZeroKey), ErrorKind::Malformed, "block 2 has non-zero bytes");
        // The 16 bytes left after 42 entries of a 1 KiB block must be zero.
        IndexSpec tail = sampleSpec();
        tail.editBlocks = [](QList<QByteArray> &blocks) { blocks[0][1023] = 1; };
        VERIFY_ERROR(parseBuilt(tail), ErrorKind::Malformed, "block 0 has non-zero bytes");
        IndexSpec empty = sampleSpec();
        empty.blocks[1] = {};
        VERIFY_ERROR(parseBuilt(empty), ErrorKind::Malformed, "block 1 holds no entry");
        IndexSpec count = sampleSpec();
        count.count = 89;
        VERIFY_ERROR(parseBuilt(count), ErrorKind::Mismatch, "holds 90 entries, its footer counts 89");
    }

    void looseIndex()
    {
        const auto index = parseLoose(looseSpec());
        VERIFY_OK(index);
        QCOMPARE(index->blockEntryCounts(), (QList<qsizetype>{51, 51, 8}));
        QCOMPARE(index->entries().size(), 110);
        QCOMPARE(index->footer().offsetBytes, quint8(0));
        for (int n = 1; n <= 110; ++n) {
            const auto found = index->find(numbered(n));
            QVERIFY(found.has_value());
            QCOMPARE(found->size, quint64(n) * 70000);
        }
        QVERIFY(!index->find(numbered(0)).has_value());
        QVERIFY(!index->find(numbered(111)).has_value());

        // Blizzard's profile: 4 KiB blocks of 204 entries and 16 bytes of
        // padding; 205 entries make a full block and one of a single entry.
        IndexSpec real;
        real.offsetBytes = 0;
        real.blockKiB = 4;
        QList<Entry> full;
        for (int n = 1; n <= 204; ++n)
            full.append(Entry{numbered(n), 64654, 0});
        real.blocks = {full, {Entry{numbered(205), 473276833, 0}}};
        const auto realIndex = parseLoose(real);
        VERIFY_OK(realIndex);
        QCOMPARE(realIndex->blockEntryCounts(), (QList<qsizetype>{204, 1}));
        QCOMPARE(realIndex->find(numbered(205))->size, quint64(473276833));
        IndexSpec realTail = real;
        realTail.editBlocks = [](QList<QByteArray> &blocks) { blocks[0][4095] = 1; };
        VERIFY_ERROR(parseLoose(realTail), ErrorKind::Malformed, "block 0 has non-zero bytes");

        // Every size width from 1 to 8 bytes.
        for (quint8 width = 1; width <= 8; ++width) {
            IndexSpec sized = looseSpec();
            sized.sizeBytes = width;
            const quint64 largest = width == 8 ? ~quint64(0) : (quint64(1) << (8 * width)) - 1;
            sized.blocks = {{Entry{numbered(1), 1, 0}, Entry{numbered(2), largest, 0}}};
            const auto parsed = parseLoose(sized);
            VERIFY_OK(parsed);
            QCOMPARE(parsed->entries().last().size, largest);
        }
    }

    // Each check of the shared layout, reached in a loose-object index, and
    // the two kinds refusing each other.
    void looseIndexRefusals()
    {
        const BuiltIndex good = buildIndex(looseSpec());
        VERIFY_OK(parseFileIndex(good.bytes, good.name));
        VERIFY_ERROR(parseFileIndex(QByteArray(27, '\0'), Md5{}), ErrorKind::Malformed, "loose-object index: the index is 27 bytes");
        VERIFY_ERROR(parseFileIndex(good.bytes, numbered(7)), ErrorKind::Mismatch, "is not the index's name");
        VERIFY_ERROR(parseArchiveIndex(good.bytes, good.name), ErrorKind::Unsupported, "without offsets");
        const BuiltIndex archive = buildIndex(sampleSpec());
        VERIFY_ERROR(parseFileIndex(archive.bytes, archive.name), ErrorKind::Unsupported, "4-byte offsets is not a loose-object index");

        IndexSpec footerHash = looseSpec();
        footerHash.breakFooterHash = true;
        VERIFY_ERROR(parseLoose(footerHash), ErrorKind::Mismatch, "footer's checksum");
        IndexSpec version = looseSpec();
        version.version = 2;
        VERIFY_ERROR(parseLoose(version), ErrorKind::Unsupported, "version 2");
        IndexSpec keys = looseSpec();
        keys.keyBytes = 9;
        VERIFY_ERROR(parseLoose(keys), ErrorKind::Unsupported, "9-byte keys");
        IndexSpec sizes = looseSpec();
        sizes.sizeBytes = 0;
        VERIFY_ERROR(parseLoose(sizes), ErrorKind::Unsupported, "0-byte sizes");
        sizes.sizeBytes = 9;
        VERIFY_ERROR(parseLoose(sizes), ErrorKind::Unsupported, "9-byte sizes");
        IndexSpec toc = looseSpec();
        toc.breakTocHash = true;
        VERIFY_ERROR(parseLoose(toc), ErrorKind::Mismatch, "TOC's checksum");
        IndexSpec block = looseSpec();
        block.editToc = [](QByteArray &bytes) { bytes[3 * 16 + 16] = static_cast<char>(bytes.at(3 * 16 + 16) ^ 1); };
        VERIFY_ERROR(parseLoose(block), ErrorKind::Mismatch, "block 2 does not match its checksum");
        IndexSpec lastKey = looseSpec();
        lastKey.editToc = [](QByteArray &bytes) { bytes[15] = 0; };
        VERIFY_ERROR(parseLoose(lastKey), ErrorKind::Mismatch, "block 0 ends with");
        IndexSpec order = looseSpec();
        std::swap(order.blocks[1][3], order.blocks[1][4]);
        VERIFY_ERROR(parseLoose(order), ErrorKind::Malformed, "block 1: key");
        IndexSpec zeroSize = looseSpec();
        zeroSize.blocks[2][1].size = 0;
        VERIFY_ERROR(parseLoose(zeroSize), ErrorKind::Malformed, "has size zero");
        IndexSpec padding = looseSpec();
        padding.editBlocks = [](QList<QByteArray> &blocks) { blocks[0][1023] = 1; };
        VERIFY_ERROR(parseLoose(padding), ErrorKind::Malformed, "block 0 has non-zero bytes");
        IndexSpec empty = looseSpec();
        empty.blocks[1] = {};
        VERIFY_ERROR(parseLoose(empty), ErrorKind::Malformed, "block 1 holds no entry");
        IndexSpec count = looseSpec();
        count.count = 111;
        VERIFY_ERROR(parseLoose(count), ErrorKind::Mismatch, "holds 110 entries, its footer counts 111");

        for (qsizetype length = 0; length < good.bytes.size(); length += 7)
            QVERIFY(!parseFileIndex(QByteArrayView(good.bytes).first(length), good.name).ok());
        for (qsizetype i = 0; i < good.bytes.size(); i += 13) {
            QByteArray copy = good.bytes;
            copy[i] = static_cast<char>(copy.at(i) ^ 0x10);
            QVERIFY(!parseFileIndex(copy, good.name).ok());
        }
    }

    // The synthetic build's loose-object index, as its CDN config names it:
    // every loose object at its length, no archive member.
    void syntheticLooseIndex()
    {
        const tavern::test::SyntheticBuild &build = tavern::test::standardBuilds().base;
        QVERIFY(build.fileIndex.has_value());
        const QByteArray bytes = build.whole.value("/" + cdnPath(u"tpr/hs", CdnArea::Data, *build.fileIndex, u".index")->toLatin1());
        const auto index = parseFileIndex(bytes, *build.fileIndex);
        VERIFY_OK(index);
        QCOMPARE(index->footer().offsetBytes, quint8(0));
        QCOMPARE(index->footer().sizeBytes, quint8(4));
        qsizetype loose = 0, archived = 0;
        for (const tavern::test::SyntheticObject &object : build.objects) {
            const auto found = index->find(object.encodingKey);
            if (object.loose) {
                ++loose;
                QVERIFY(found.has_value());
                QCOMPARE(found->size, object.encodedSize);
            } else {
                ++archived;
                QVERIFY(!found.has_value());
            }
        }
        QCOMPARE(index->entries().size(), loose);
        QCOMPARE(qint64(index->footer().entryCount), qint64(loose));
        QVERIFY(loose >= 10 && archived > 300);
    }

    // Blizzard's loose-object index of the recorded build, when it was
    // fetched (not recorded): its measured numbers, the recorded loose
    // object listed at its length, the recorded archive members not.
    void recordedBuildLooseIndex()
    {
        const QString path = qEnvironmentVariable("TAVERN_LOOSE_INDEX");
        if (path.isEmpty())
            QSKIP("TAVERN_LOOSE_INDEX is not set (the index is fetched, not recorded)");
        TAVERN_REQUIRE_RECORDING();
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        const auto cdn = parseCdnConfig(recordedFile(QStringLiteral("dfe3d976961f045f3b057ee3b984b565.cdnconfig")));
        VERIFY_OK(cdn);
        QVERIFY(cdn->fileIndex.has_value());
        QCOMPARE(toHex(*cdn->fileIndex), QStringLiteral("9530fc99df2d8ee12b032562f62a9098"));
        QCOMPARE(quint64(bytes.size()), cdn->fileIndexSize.value_or(0));
        const auto index = parseFileIndex(bytes, *cdn->fileIndex);
        VERIFY_OK(index);
        const ArchiveIndexFooter &footer = index->footer();
        QCOMPARE(footer.blockSizeKiB, quint8(4));
        QCOMPARE(footer.offsetBytes, quint8(0));
        QCOMPARE(footer.sizeBytes, quint8(4));
        QCOMPARE(footer.keyBytes, quint8(16));
        QCOMPARE(footer.hashBytes, quint8(8));
        QCOMPARE(footer.entryCount, quint32(76543));
        QCOMPARE(index->blockCount(), 376);
        QCOMPARE(index->entries().size(), 76543);
        QCOMPARE(index->blockEntryCounts().first(), 204);
        QCOMPARE(index->blockEntryCounts().last(), 43);

        const auto loose = index->find(key("40563c9104d6e73f4fb15e288213aba7"));
        QVERIFY(loose.has_value());
        QCOMPARE(loose->size, quint64(recordedFile(QStringLiteral("40563c9104d6e73f4fb15e288213aba7.loose")).size()));
        int archived = 0;
        for (const char *name : {"01a1eb34da1545335a6de51713f60a47", "76ac32f6a96482834d4b2e5e55a117cd", "839fbe893e28e1e82cd1b8f22b45821c"}) {
            const auto archiveIndex = recordedIndex(name);
            VERIFY_OK(archiveIndex);
            for (const ArchiveIndexEntry &entry : archiveIndex->entries()) {
                QVERIFY2(!index->find(entry.encodingKey), qPrintable(toHex(entry.encodingKey)));
                ++archived;
            }
        }
        qInfo("loose-object index: %lld entries, %lld blocks; none of the %d entries of the three recorded archive indexes listed",
              qlonglong(index->entries().size()), qlonglong(index->blockCount()), archived);
    }

    // Every prefix of the sample and a spread of single-byte changes of
    // each build's first index: an error each, never a crash.
    void truncatedAndCorrupted_data() { addBuildRows(); }

    void truncatedAndCorrupted()
    {
        QFETCH(QString, directory);
        const BuiltIndex good = buildIndex(sampleSpec());
        for (qsizetype length = 0; length < good.bytes.size(); ++length)
            QVERIFY(!parseArchiveIndex(QByteArrayView(good.bytes).first(length), good.name).ok());
        const QString file = tavern::test::buildFileOfRole(directory, QStringLiteral("archive index"));
        const QByteArray recorded = buildFile(directory, file);
        QVERIFY(!recorded.isEmpty());
        const Md5 name = key(qPrintable(file.left(32)));
        for (qsizetype i = 0; i < recorded.size(); i += 61) {
            QByteArray copy = recorded;
            copy[i] = static_cast<char>(copy.at(i) ^ 0x10);
            QVERIFY(!parseArchiveIndex(copy, name).ok());
        }
    }
};

QTEST_GUILESS_MAIN(TestArchiveIndex)
#include "tst_archiveindex.moc"
