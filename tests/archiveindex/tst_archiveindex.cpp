// SPDX-License-Identifier: GPL-3.0-or-later
// The archive index parser, checked against the three recorded indexes and
// the numbers of behaviour card doc-3 (its "Jak sprawdzić" table;
// tools/verify_fixture_formats.py prints "INDEX blocks=7 entries=1056
// TOC=137c8973f5d6528c footer=fac976710efe7907"), against small indexes
// built here to reach each refusal, and end to end, offline: from a path in
// the install manifest to its content key, its encoding key, the archive
// index entry or the loose object, the recorded bytes, the BLTE decoder and
// the MD5 of the result, which must be the content key again.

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
#include "fixtures.h"
#include "installmanifest.h"
#include "md5.h"
#include "tactconfig.h"
#include "tactsource.h"

using namespace tavern;
using tavern::test::fixturePath;
using tavern::test::recordedBuild;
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

Result<ArchiveIndex> recordedIndex(const char *name)
{
    return parseArchiveIndex(recordedFile(QString::fromLatin1(name) + QStringLiteral(".index")), key(name));
}

QString recordedDirectory()
{
    return fixturePath(QLatin1String(recordedBuild));
}

// What the build's own tables say about the recorded build.
struct Build {
    BuildConfig build;
    CdnConfig cdn;
    QString host;
    QString path;
    QByteArray encodingBytes;
    QByteArray manifestBytes;
};

Build recordedBuildTables()
{
    Build out;
    const auto build = parseBuildConfig(recordedFile(QStringLiteral("db9bf1be15b694c65a3d16cf89c85b75.buildconfig")));
    const auto cdn = parseCdnConfig(recordedFile(QStringLiteral("dfe3d976961f045f3b057ee3b984b565.cdnconfig")));
    if (!build || !cdn)
        qFatal("the recorded configs do not parse");
    out.build = *build;
    out.cdn = *cdn;
    out.host = QStringLiteral("level3.blizzard.com");
    out.path = QStringLiteral("tpr/hs");
    const auto encoding = decodeBlte(recordedFile(QStringLiteral("6d15191971932deee40407ac0b0c0c56.encoding")),
                                     BlteExpected{build->encoding.encodingKey, build->encoding.contentKey,
                                                  build->encodingEncodedSize, build->encodingDecodedSize});
    const auto manifest = decodeBlte(recordedFile(QStringLiteral("5022101dc4f7e58e2593e40f0330c6dc.install")),
                                     BlteExpected{*build->installEncodingKey, build->installContentKey,
                                                  build->installEncodedSize, build->installDecodedSize});
    if (!encoding || !manifest)
        qFatal("the recorded encoding table or install manifest does not decode");
    out.encodingBytes = encoding->content;
    out.manifestBytes = manifest->content;
    return out;
}

} // namespace

class TestArchiveIndex : public QObject {
    Q_OBJECT

private slots:
    // The card's numbers for the first archive of the CDN config.
    void recordedFirstIndex()
    {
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
        // The layout the card gives: 7 blocks, the TOC from 28 672, the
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

        // As the card notes, none of its keys belongs to this build.
        const Build tables = recordedBuildTables();
        const auto encoding = parseEncodingTable(tables.encodingBytes);
        VERIFY_OK(encoding);
        qsizetype inBuild = 0;
        for (const ArchiveIndexEntry &entry : index->entries())
            inBuild += encoding->findEncoded(entry.encodingKey).has_value();
        QCOMPARE(inBuild, 0);
    }

    void recordedSelectedIndexes()
    {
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
    void recordedObjectsMatchIndexJson()
    {
        const QJsonObject index = QJsonDocument::fromJson(recordedFile(QStringLiteral("index.json"))).object();
        int ranges = 0;
        int loose = 0;
        int indexes = 0;
        for (const QJsonValue &value : index.value(QLatin1String("files")).toArray()) {
            const QJsonObject record = value.toObject();
            const QString role = record.value(QLatin1String("role")).toString();
            const QString file = record.value(QLatin1String("file")).toString();
            const QString url = record.value(QLatin1String("url")).toString();
            if (role == QLatin1String("selected archive index")) {
                ++indexes;
                const auto archive = md5FromHex(file.left(32));
                QVERIFY(archive.has_value());
                QCOMPARE(*archiveIndexUrl(u"level3.blizzard.com", u"tpr/hs", *archive), url);
                const auto parsed = parseArchiveIndex(recordedFile(file), *archive);
                VERIFY_OK(parsed);
                QVERIFY(parsed->find(*md5FromHex(record.value(QLatin1String("encoding_key")).toString())).has_value());
            } else if (role == QLatin1String("selected archive range")) {
                ++ranges;
                const auto archive = md5FromHex(file.left(32));
                QVERIFY(archive.has_value());
                QCOMPARE(*dataUrl(u"level3.blizzard.com", u"tpr/hs", *archive), url);
                const auto parsed = parseArchiveIndex(recordedFile(file.left(32) + QStringLiteral(".index")), *archive);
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
                QCOMPARE(*dataUrl(u"level3.blizzard.com", u"tpr/hs", *encodingKey), url);
            }
        }
        QCOMPARE(indexes, 2);
        QCOMPARE(ranges, 2);
        QCOMPARE(loose, 1);
    }

    // The offline chain: path -> content key -> encoding key -> archive
    // index entry (or loose object) -> recorded bytes -> BLTE -> MD5. The
    // three files are the ones bin/record-fixtures chooses: the smallest
    // selected file of each encoding spec stored in an archive ('z' and
    // 'n'), and the smallest selected file stored loose.
    void pathToContentOffline_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<bool>("inArchive");
        QTest::addColumn<QString>("modes");
        QTest::newRow("archive, zlib")
            << QStringLiteral("BlizzardBrowser/BlizzardBrowser.app/Contents/Frameworks/BlizzardBrowser Helper (GPU).app/Contents/PkgInfo")
            << true << QStringLiteral("Z");
        QTest::newRow("archive, stored") << QStringLiteral("Data/OSX/initial_bgs_global-0516e06c-texture-0.unity3d") << true
                                         << QStringLiteral("N");
        QTest::newRow("loose, stored") << QStringLiteral("Data/OSX/playsound_base_enus-0dbe0cab-audio-0.unity3d") << false
                                       << QString(33, u'N');
    }

    void pathToContentOffline()
    {
        QFETCH(QString, path);
        QFETCH(bool, inArchive);
        QFETCH(QString, modes);
        const Build tables = recordedBuildTables();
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
        RecordedSource source(recordedDirectory());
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
        QCOMPARE(indexesRead, 3);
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
        RecordedSource source(recordedDirectory());
        VERIFY_ERROR(source.archiveRange(key("839fbe893e28e1e82cd1b8f22b45821c"), 268435388, 50), ErrorKind::NotFound, "is not in");
        VERIFY_ERROR(source.archiveRange(key("839fbe893e28e1e82cd1b8f22b45821c"), 0, 0), ErrorKind::Malformed, "is not a range");
        VERIFY_ERROR(source.archiveRange(key("839fbe893e28e1e82cd1b8f22b45821c"), ~quint64(0), 2), ErrorKind::Malformed,
                     "is not a range");
        VERIFY_ERROR(source.object(TactObject::LooseObject, key("839fbe893e28e1e82cd1b8f22b45821c")), ErrorKind::NotFound, "is not in");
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

    // Every prefix of the sample and a spread of single-byte changes of the
    // recorded index: an error each, never a crash.
    void truncatedAndCorrupted()
    {
        const BuiltIndex good = buildIndex(sampleSpec());
        for (qsizetype length = 0; length < good.bytes.size(); ++length)
            QVERIFY(!parseArchiveIndex(QByteArrayView(good.bytes).first(length), good.name).ok());
        const QByteArray recorded = recordedFile(QStringLiteral("01a1eb34da1545335a6de51713f60a47.index"));
        const Md5 name = key("01a1eb34da1545335a6de51713f60a47");
        for (qsizetype i = 0; i < recorded.size(); i += 61) {
            QByteArray copy = recorded;
            copy[i] = static_cast<char>(copy.at(i) ^ 0x10);
            QVERIFY(!parseArchiveIndex(copy, name).ok());
        }
    }
};

QTEST_GUILESS_MAIN(TestArchiveIndex)
#include "tst_archiveindex.moc"
