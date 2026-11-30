// SPDX-License-Identifier: GPL-3.0-or-later
// The encoding table parser, checked against the table of every build under
// test (tests/fixtures.h: the synthetic builds and any recording) and the
// numbers in its expected.json, against the recorded table and the numbers
// an independent reader gives (tools/verify_fixture_formats.py prints:
// "EN pages=433+285 MD5 OK; CKeys=46320 EKeys=46320 ESpecs=6"), against
// every entry of each build's install manifest, and against small tables
// built here to reach each
// refusal: header variants, sections past the end, page checksums, first
// keys, key order, padding, records that cross a page, ESpec numbers.

#include <QElapsedTimer>
#include <QtTest>

#include "blte.h"
#include "encodingtable.h"
#include "fixtures.h"
#include "installmanifest.h"
#include "md5.h"
#include "tactconfig.h"

using namespace tavern;
using tavern::test::BuildUnderTest;
using tavern::test::buildExpected;
using tavern::test::buildFileByRole;
using tavern::test::buildsUnderTest;
using tavern::test::recordedDirectory;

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

// A key whose first two bytes are `n`, so keys made from rising numbers
// rise; `fill` sets the other bytes.
Md5 numbered(int n, quint8 fill = 0x11)
{
    Md5 k{};
    k.fill(fill);
    k[0] = static_cast<quint8>((n >> 8) & 0xff);
    k[1] = static_cast<quint8>(n & 0xff);
    return k;
}

void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int shift = 8 * (width - 1); shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

void appendKey(QByteArray &out, const Md5 &k)
{
    out.append(reinterpret_cast<const char *>(k.data()), qsizetype(k.size()));
}

struct ContentRecord {
    Md5 contentKey;
    quint64 size = 0;
    QList<Md5> encodingKeys;
};

struct EncodedRecord {
    Md5 encodingKey;
    quint32 espec = 0;
    quint64 size = 0;
};

// The parts of a synthetic table, each one easy to break on purpose.
struct Table {
    QByteArray header;
    QByteArray especs;
    QList<QByteArray> contentPages;
    QList<Md5> contentFirst;
    QList<QByteArray> encodedPages;
    QList<Md5> encodedFirst;
    QByteArray tail = "b:{*=z}";
    quint16 pageKiB = 1;

    // Joins the parts; the page indexes get each page's real MD5 unless a
    // test asks otherwise.
    QByteArray bytes(bool realChecksums = true) const
    {
        QByteArray out = header;
        out += especs;
        for (qsizetype i = 0; i < contentPages.size(); ++i) {
            appendKey(out, contentFirst.at(i));
            Md5 sum = md5Of(contentPages.at(i));
            if (!realChecksums)
                sum[0] ^= 1;
            appendKey(out, sum);
        }
        for (const QByteArray &page : contentPages)
            out += page;
        for (qsizetype i = 0; i < encodedPages.size(); ++i) {
            appendKey(out, encodedFirst.at(i));
            appendKey(out, md5Of(encodedPages.at(i)));
        }
        for (const QByteArray &page : encodedPages)
            out += page;
        return out + tail;
    }
};

QByteArray makeHeader(quint16 pageKiB, quint32 contentPages, quint32 encodedPages, quint32 especSize, quint8 version = 1,
                      quint8 keyLength = 16, quint8 flags = 0)
{
    QByteArray header("EN");
    header.append(static_cast<char>(version));
    header.append(static_cast<char>(keyLength));
    header.append(static_cast<char>(keyLength));
    appendBe(header, pageKiB, 2);
    appendBe(header, pageKiB, 2);
    appendBe(header, contentPages, 4);
    appendBe(header, encodedPages, 4);
    header.append(static_cast<char>(flags));
    appendBe(header, especSize, 4);
    return header;
}

QByteArray contentPage(const QList<ContentRecord> &records, qsizetype pageSize)
{
    QByteArray page;
    for (const ContentRecord &record : records) {
        page.append(static_cast<char>(record.encodingKeys.size()));
        appendBe(page, record.size, 5);
        appendKey(page, record.contentKey);
        for (const Md5 &k : record.encodingKeys)
            appendKey(page, k);
    }
    page.append(QByteArray(pageSize - page.size(), '\0'));
    return page;
}

QByteArray encodedPage(const QList<EncodedRecord> &records, qsizetype pageSize, bool endRecord)
{
    QByteArray page;
    for (const EncodedRecord &record : records) {
        appendKey(page, record.encodingKey);
        appendBe(page, record.espec, 4);
        appendBe(page, record.size, 5);
    }
    if (endRecord) {
        page.append(QByteArray(16, '\0'));
        page.append(QByteArray(4, '\xff'));
        page.append(QByteArray(5, '\0'));
    }
    page.append(QByteArray(pageSize - page.size(), '\0'));
    return page;
}

// Two content pages and two encoded pages; content n has encoding key
// numbered(n, 0x22), so every lookup can be checked.
Table sampleTable()
{
    Table table;
    table.pageKiB = 1;
    const qsizetype pageSize = 1024;
    const QByteArray especs("b:{*=n}\0b:{*=z}\0", 16);
    table.especs = especs;
    QList<QList<ContentRecord>> content(2);
    QList<QList<EncodedRecord>> encoded(2);
    for (int n = 1; n <= 40; ++n) {
        const qsizetype page = n <= 20 ? 0 : 1;
        content[page].append(ContentRecord{numbered(n), quint64(n) * 1000, {numbered(n, 0x22)}});
        encoded[page].append(EncodedRecord{numbered(n, 0x22), quint32(n % 2), quint64(n) * 900});
    }
    // One content with two encodings.
    content[1].last().encodingKeys.append(numbered(41, 0x22));
    encoded[1].append(EncodedRecord{numbered(41, 0x22), 0, 41 * 900});
    for (qsizetype i = 0; i < 2; ++i) {
        table.contentPages.append(contentPage(content.at(i), pageSize));
        table.contentFirst.append(content.at(i).first().contentKey);
        table.encodedPages.append(encodedPage(encoded.at(i), pageSize, i == 1));
        table.encodedFirst.append(encoded.at(i).first().encodingKey);
    }
    table.header = makeHeader(1, 2, 2, quint32(especs.size()));
    return table;
}

// A build's encoding table or install manifest, decoded.
QByteArray decoded(const QString &directory, const char *role)
{
    const auto build = parseBuildConfig(buildFileByRole(directory, QStringLiteral("build config")));
    if (!build)
        qFatal("the build config of %s does not parse", qPrintable(directory));
    const bool encoding = QByteArray(role) == "encoding table";
    const auto object = decodeBlte(buildFileByRole(directory, QString::fromLatin1(role)),
                                   encoding ? BlteExpected{build->encoding.encodingKey, build->encoding.contentKey,
                                                           build->encodingEncodedSize, build->encodingDecodedSize}
                                            : BlteExpected{*build->installEncodingKey, build->installContentKey,
                                                           build->installEncodedSize, build->installDecodedSize});
    if (!object)
        qFatal("the %s of %s does not decode: %s", role, qPrintable(directory), qUtf8Printable(object.error().message));
    return object->content;
}

void addBuildRows(bool withUpdate = true)
{
    QTest::addColumn<QString>("directory");
    for (const BuildUnderTest &build : buildsUnderTest())
        if (withUpdate || build.name != QLatin1String("synthetic update"))
            QTest::newRow(qPrintable(build.name)) << build.directory;
}

} // namespace

class TestEncodingTable : public QObject {
    Q_OBJECT

private slots:
    // Every build's table against the numbers in its expected.json.
    void everyBuildsTable_data() { addBuildRows(); }

    void everyBuildsTable()
    {
        QFETCH(QString, directory);
        const QByteArray data = decoded(directory, "encoding table");
        const QJsonObject expected = buildExpected(directory).value(QLatin1String("encoding")).toObject();
        const auto number = [&](const char *name) { return expected.value(QLatin1String(name)).toInteger(-1); };
        const auto table = parseEncodingTable(data);
        VERIFY_OK(table);
        QCOMPARE(qint64(table->contentPageCount()), number("content_pages"));
        QCOMPARE(qint64(table->encodedPageCount()), number("encoded_pages"));
        QCOMPARE(qint64(table->contentPageSize()), 1024 * number("content_page_kib"));
        QCOMPARE(qint64(table->encodedPageSize()), 1024 * number("encoded_page_kib"));
        QCOMPARE(qint64(table->contentCount()), number("content_keys"));
        QCOMPARE(qint64(table->encodedCount()), number("encoded_keys"));
        QCOMPARE(qint64(table->especs().size()), number("especs"));
        qsizetype dictionary = 0;
        for (const QString &espec : table->especs())
            dictionary += espec.size() + 1;
        QCOMPARE(qint64(dictionary), number("espec_block_bytes"));
        QCOMPARE(QString::fromLatin1(table->tableEspec()), expected.value(QLatin1String("file_espec")).toString());
        // The section offsets follow from the counts.
        QCOMPARE(22 + dictionary + qsizetype(table->contentPageCount()) * (32 + 4096) + qsizetype(table->encodedPageCount()) * (32 + 4096)
                     + table->tableEspec().size(),
                 data.size());
        QCOMPARE(toHex(table->contentAt(0).contentKey), expected.value(QLatin1String("content_key_min")).toString());
        QCOMPARE(toHex(table->contentAt(table->contentCount() - 1).contentKey), expected.value(QLatin1String("content_key_max")).toString());
        QCOMPARE(toHex(table->encodedObjects().first().encodingKey), expected.value(QLatin1String("encoded_key_min")).toString());
        QCOMPARE(toHex(table->encodedObjects().last().encodingKey), expected.value(QLatin1String("encoded_key_max")).toString());
        qsizetype crossReferenced = 0;
        qsizetype most = 0;
        for (qsizetype i = 0; i < table->contentCount(); ++i) {
            const EncodingContent content = table->contentAt(i);
            most = std::max<qsizetype>(most, qsizetype(content.encodingKeys.size()));
            crossReferenced += table->findEncoded(content.encodingKeys.front()).has_value();
        }
        QCOMPARE(qint64(most), number("most_encoding_keys_per_content"));
        QCOMPARE(crossReferenced, table->contentCount());
    }

    // The install manifest's own keys, as the build config names them; its
    // ESpec is its two sections (the header and tags compressed, the
    // entries stored).
    void installManifestEntry_data() { addBuildRows(); }

    void installManifestEntry()
    {
        QFETCH(QString, directory);
        const auto table = parseEncodingTable(decoded(directory, "encoding table"));
        VERIFY_OK(table);
        const auto build = parseBuildConfig(buildFileByRole(directory, QStringLiteral("build config")));
        VERIFY_OK(build);
        const auto content = table->findContent(build->installContentKey);
        QVERIFY(content.has_value());
        QCOMPARE(content->contentSize, build->installDecodedSize.value());
        QCOMPARE(content->encodingKeys.size(), std::size_t(1));
        QCOMPARE(content->encodingKeys.front(), build->installEncodingKey.value());
        const auto object = table->findEncoded(content->encodingKeys.front());
        QVERIFY(object.has_value());
        QCOMPARE(object->encodedSize, build->installEncodedSize.value());
        const qint64 entries = buildExpected(directory).value(QLatin1String("install")).toObject().value(QLatin1String("entries_start")).toInteger();
        QCOMPARE(table->especs().at(qsizetype(object->especIndex)),
                 QStringLiteral("b:{%1=z,%2=n}").arg(entries).arg(qint64(content->contentSize) - entries));
        QVERIFY(!table->findContent(key("00000000000000000000000000000000")).has_value());
        QVERIFY(!table->findContent(key("ffffffffffffffffffffffffffffffff")).has_value());
        // An encoding key is not a content key.
        QVERIFY(!table->findContent(build->installEncodingKey.value()).has_value());
    }

    // The measured numbers for the recorded table.
    void recordedTable()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray recorded = decoded(recordedDirectory(), "encoding table");
        QCOMPARE(recorded.size(), 2964085);
        const auto table = parseEncodingTable(recorded);
        VERIFY_OK(table);
        QCOMPARE(table->contentPageCount(), 433u);
        QCOMPARE(table->encodedPageCount(), 285u);
        QCOMPARE(table->contentPageSize(), 4096u);
        QCOMPARE(table->encodedPageSize(), 4096u);
        QCOMPARE(table->contentCount(), 46320);
        QCOMPARE(table->encodedCount(), 46320);
        QCOMPARE(table->especs().size(), 6);
        qsizetype dictionary = 0;
        for (const QString &espec : table->especs())
            dictionary += espec.size() + 1;
        QCOMPARE(dictionary, 106);
        QCOMPARE(table->especs().at(1), QStringLiteral("b:64K*=n"));
        QCOMPARE(table->tableEspec(), QByteArray("b:{22=n,106=z,13856=n,1773568=n,9120=n,1167360=n,*=z}"));
        QCOMPARE(table->tableEspec().size(), 53);
        // The section offsets follow from the counts:
        // 22 + 106 = 128, + 433 * 32 = 13 984, + 433 * 4096 = 1 787 552,
        // + 285 * 32 = 1 796 672, + 285 * 4096 = 2 964 032, + 53 = the end.
        QCOMPARE(22 + 106 + 433 * 32 + 433 * 4096 + 285 * 32 + 285 * 4096 + 53, recorded.size());

        // The extreme keys, in record order.
        QCOMPARE(toHex(table->contentAt(0).contentKey), QStringLiteral("00003470fb6909d5859dbbb0208c6bf0"));
        QCOMPARE(toHex(table->contentAt(table->contentCount() - 1).contentKey), QStringLiteral("fffe347c34767611112ef76ca4af2160"));
        QCOMPARE(toHex(table->encodedObjects().first().encodingKey), QStringLiteral("0001b9d35ec1cef623f60612e9bb1046"));
        QCOMPARE(toHex(table->encodedObjects().last().encodingKey), QStringLiteral("fffe0eea3d93ed4bb7c2cf4d29bc3217"));

        // Every content record has one encoding key, and every one of them is
        // in the encoding-key pages.
        qsizetype single = 0;
        qsizetype crossReferenced = 0;
        for (qsizetype i = 0; i < table->contentCount(); ++i) {
            const EncodingContent content = table->contentAt(i);
            single += content.encodingKeys.size() == 1;
            crossReferenced += table->findEncoded(content.encodingKeys.front()).has_value();
        }
        QCOMPARE(single, 46320);
        QCOMPARE(crossReferenced, 46320);
    }

    // The install manifest's own keys, as the build config and the
    // recording name them.
    void recordedInstallManifestEntry()
    {
        TAVERN_REQUIRE_RECORDING();
        const auto table = parseEncodingTable(decoded(recordedDirectory(), "encoding table"));
        VERIFY_OK(table);
        const auto content = table->findContent(key("fb2177ba7265ff0a4b351d6c3956c509"));
        QVERIFY(content.has_value());
        QCOMPARE(content->contentSize, 4174043u);
        QCOMPARE(content->encodingKeys.size(), std::size_t(1));
        QCOMPARE(toHex(content->encodingKeys.front()), QStringLiteral("5022101dc4f7e58e2593e40f0330c6dc"));
        const auto object = table->findEncoded(content->encodingKeys.front());
        QVERIFY(object.has_value());
        QCOMPARE(object->encodedSize, 3692543u);
        QCOMPARE(table->especs().at(qsizetype(object->especIndex)), QStringLiteral("b:{485996=z,3688047=n}"));
        QVERIFY(!table->findContent(key("00000000000000000000000000000000")).has_value());
        QVERIFY(!table->findContent(key("ffffffffffffffffffffffffffffffff")).has_value());
        // An encoding key is not a content key.
        QVERIFY(!table->findContent(key("5022101dc4f7e58e2593e40f0330c6dc")).has_value());
    }

    // Acceptance criterion 2: the lookup works for every entry of the
    // install manifest, with the size the manifest gives.
    void everyManifestEntryResolves_data() { addBuildRows(); }

    void everyManifestEntryResolves()
    {
        QFETCH(QString, directory);
        const auto table = parseEncodingTable(decoded(directory, "encoding table"));
        VERIFY_OK(table);
        const auto manifest = parseInstallManifest(decoded(directory, "install manifest"));
        VERIFY_OK(manifest);
        const qsizetype entries = qsizetype(buildExpected(directory).value(QLatin1String("install")).toObject().value(QLatin1String("entries")).toInteger());
        QCOMPARE(manifest->entries().size(), entries);
        QElapsedTimer timer;
        timer.start();
        qsizetype found = 0;
        qsizetype sameSize = 0;
        for (const InstallEntry &entry : manifest->entries()) {
            const auto content = table->findContent(entry.contentKey);
            if (!content)
                continue;
            ++found;
            sameSize += content->contentSize == entry.size;
        }
        const qint64 elapsed = timer.nsecsElapsed();
        QCOMPARE(found, entries);
        QCOMPARE(sameSize, entries);
        qInfo("%lld lookups in %.2f ms", static_cast<long long>(entries), double(elapsed) / 1e6);
        // A binary search (46 320 records in the recorded build); a linear
        // scan would take seconds, this takes well under one.
        QVERIFY(elapsed < 1'000'000'000);
    }

    void sampleTableParses()
    {
        const Table sample = sampleTable();
        const auto table = parseEncodingTable(sample.bytes());
        VERIFY_OK(table);
        QCOMPARE(table->contentCount(), 40);
        QCOMPARE(table->encodedCount(), 41);
        QCOMPARE(table->especs(), (QList<QString>{QStringLiteral("b:{*=n}"), QStringLiteral("b:{*=z}")}));
        QCOMPARE(table->tableEspec(), QByteArray("b:{*=z}"));
        for (int n = 1; n <= 40; ++n) {
            const auto content = table->findContent(numbered(n));
            QVERIFY(content.has_value());
            QCOMPARE(content->contentSize, quint64(n) * 1000);
            QCOMPARE(content->encodingKeys.front(), numbered(n, 0x22));
            const auto object = table->findEncoded(numbered(n, 0x22));
            QVERIFY(object.has_value());
            QCOMPARE(object->encodedSize, quint64(n) * 900);
            QCOMPARE(object->especIndex, quint32(n % 2));
        }
        const auto twoVariants = table->findContent(numbered(40));
        QCOMPARE(twoVariants->encodingKeys.size(), std::size_t(2));
        QCOMPARE(twoVariants->encodingKeys[1], numbered(41, 0x22));
        QVERIFY(!table->findContent(numbered(0)).has_value());
        QVERIFY(!table->findContent(numbered(41)).has_value());
        QVERIFY(!table->findContent(numbered(5, 0x12)).has_value());
        QVERIFY(!table->findEncoded(numbered(5)).has_value());

        // A table with plain zero padding instead of the end record.
        Table padded = sampleTable();
        padded.encodedPages[1] = encodedPage({EncodedRecord{numbered(21, 0x22), 1, 1}}, 1024, false);
        VERIFY_OK(parseEncodingTable(padded.bytes()));
        // And one without a table ESpec at the end.
        Table noTail = sampleTable();
        noTail.tail.clear();
        VERIFY_OK(parseEncodingTable(noTail.bytes()));
    }

    void headerRefusals()
    {
        const Table sample = sampleTable();
        const QByteArray good = sample.bytes();
        const quint32 especSize = quint32(sample.especs.size());
        const auto withHeader = [&](const QByteArray &header) { return header + good.sliced(22); };

        VERIFY_ERROR(parseEncodingTable(QByteArray()), ErrorKind::Malformed, "shorter than its 22-byte header");
        VERIFY_ERROR(parseEncodingTable(good.first(21)), ErrorKind::Malformed, "shorter than its 22-byte header");
        QByteArray magic = good;
        magic[1] = 'X';
        VERIFY_ERROR(parseEncodingTable(magic), ErrorKind::Malformed, "does not start with 'EN'");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 2, especSize, 2))), ErrorKind::Unsupported, "version 2");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 2, especSize, 1, 9))), ErrorKind::Unsupported,
                     "key lengths 9 and 9");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 2, especSize, 1, 16, 1))), ErrorKind::Unsupported,
                     "flags 0x01");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(0, 2, 2, especSize))), ErrorKind::Malformed, "page size is zero");
        // Sections that the header places past the end of the buffer, up to
        // counts and sizes no buffer could hold.
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 2, 0xffffffff))), ErrorKind::Malformed,
                     "ESpec dictionary");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 0xffffffff, 2, especSize))), ErrorKind::Malformed,
                     "content-key page index");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 5, 2, especSize))), ErrorKind::Malformed,
                     "content-key pages (5 of 1024 bytes) run past");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(0xffff, 2, 2, especSize))), ErrorKind::Malformed,
                     "content-key pages (2 of 67107840 bytes) run past");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 3, especSize))), ErrorKind::Malformed,
                     "encoding-key pages (3 of 1024 bytes) run past");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 0xffffffff, especSize))), ErrorKind::Malformed,
                     "encoding-key page index");
        VERIFY_ERROR(parseEncodingTable(withHeader(makeHeader(1, 2, 2, especSize - 1))), ErrorKind::Malformed,
                     "not terminated");
    }

    void pageRefusals()
    {
        // A checksum in the index.
        VERIFY_ERROR(parseEncodingTable(sampleTable().bytes(false)), ErrorKind::Mismatch, "content-key page 0 does not match");
        // A byte of a page.
        QByteArray flipped = sampleTable().bytes();
        flipped[22 + 16 + 64 + 1024 + 100] = 'x';
        VERIFY_ERROR(parseEncodingTable(flipped), ErrorKind::Mismatch, "content-key page 1 does not match");
        QByteArray flippedEncoded = sampleTable().bytes();
        flippedEncoded[flippedEncoded.size() - 7 - 1] = 'x';
        VERIFY_ERROR(parseEncodingTable(flippedEncoded), ErrorKind::Mismatch, "encoding-key page 1 does not match");

        // The index names another first key.
        Table firstKey = sampleTable();
        firstKey.contentFirst[1] = numbered(22);
        VERIFY_ERROR(parseEncodingTable(firstKey.bytes()), ErrorKind::Mismatch, "content-key page 1 starts with");
        Table encodedFirst = sampleTable();
        encodedFirst.encodedFirst[0] = numbered(0, 0x22);
        VERIFY_ERROR(parseEncodingTable(encodedFirst.bytes()), ErrorKind::Mismatch, "encoding-key page 0 starts with");

        // Keys out of order inside a page and across a page boundary.
        Table inside = sampleTable();
        inside.contentPages[0] = contentPage({ContentRecord{numbered(1), 1, {numbered(1, 0x22)}},
                                              ContentRecord{numbered(3), 1, {numbered(3, 0x22)}},
                                              ContentRecord{numbered(2), 1, {numbered(2, 0x22)}}},
                                             1024);
        VERIFY_ERROR(parseEncodingTable(inside.bytes()), ErrorKind::Malformed, "does not follow");
        Table across = sampleTable();
        across.contentPages[1] = contentPage({ContentRecord{numbered(20), 1, {numbered(20, 0x22)}}}, 1024);
        across.contentFirst[1] = numbered(20);
        VERIFY_ERROR(parseEncodingTable(across.bytes()), ErrorKind::Malformed, "content-key page 1: key");
        Table encodedAcross = sampleTable();
        encodedAcross.encodedPages[1] = encodedPage({EncodedRecord{numbered(5, 0x22), 0, 1}}, 1024, true);
        encodedAcross.encodedFirst[1] = numbered(5, 0x22);
        VERIFY_ERROR(parseEncodingTable(encodedAcross.bytes()), ErrorKind::Malformed, "encoding-key page 1: key");

        // Bytes after the zero that ends a content page.
        Table contentPadding = sampleTable();
        contentPadding.contentPages[0][1023] = 1;
        VERIFY_ERROR(parseEncodingTable(contentPadding.bytes()), ErrorKind::Malformed, "non-zero bytes after its last record");
        // A record that does not fit in what is left of the page.
        // 26 records of 38 bytes fill 988 bytes; the 27th starts in the last
        // 36 and needs 38.
        Table crossing = sampleTable();
        QList<ContentRecord> full;
        for (int n = 1; n <= 26; ++n)
            full.append(ContentRecord{numbered(n), 1, {numbered(n, 0x22)}});
        QByteArray crossingPage = contentPage(full, 988);
        crossingPage.append('\x01');
        crossingPage.append(QByteArray(35, '\x7f'));
        crossing.contentPages[0] = crossingPage;
        VERIFY_ERROR(parseEncodingTable(crossing.bytes()), ErrorKind::Malformed, "runs past the end of the page");
        Table manyKeys = sampleTable();
        manyKeys.contentPages[0] = contentPage({ContentRecord{numbered(1), 1, {numbered(1, 0x22)}}}, 1024);
        manyKeys.contentPages[0][0] = static_cast<char>(200);
        VERIFY_ERROR(parseEncodingTable(manyKeys.bytes()), ErrorKind::Malformed, "runs past the end of the page");
        // Pages with no record at all.
        Table emptyContent = sampleTable();
        emptyContent.contentPages[0] = QByteArray(1024, '\0');
        VERIFY_ERROR(parseEncodingTable(emptyContent.bytes()), ErrorKind::Malformed, "content-key page 0 holds no record");
        Table emptyEncoded = sampleTable();
        emptyEncoded.encodedPages[0] = QByteArray(1024, '\0');
        VERIFY_ERROR(parseEncodingTable(emptyEncoded.bytes()), ErrorKind::Malformed, "encoding-key page 0 holds no record");

        // An end record that is not one, and bytes after it.
        Table badEnd = sampleTable();
        QByteArray &last = badEnd.encodedPages[1];
        const qsizetype end = 21 * 25;
        last[end + 16] = 1;
        VERIFY_ERROR(parseEncodingTable(badEnd.bytes()), ErrorKind::Malformed, "zero key with ESpec");
        Table badEndSize = sampleTable();
        badEndSize.encodedPages[1][end + 24] = 1;
        VERIFY_ERROR(parseEncodingTable(badEndSize.bytes()), ErrorKind::Malformed, "zero key with ESpec");
        Table afterEnd = sampleTable();
        afterEnd.encodedPages[1][1023] = 1;
        VERIFY_ERROR(parseEncodingTable(afterEnd.bytes()), ErrorKind::Malformed, "non-zero bytes after its last record");

        // An ESpec number past the dictionary.
        Table espec = sampleTable();
        espec.encodedPages[0] = encodedPage({EncodedRecord{numbered(1, 0x22), 2, 1}}, 1024, false);
        VERIFY_ERROR(parseEncodingTable(espec.bytes()), ErrorKind::Malformed, "names ESpec 2, the dictionary has 2");
    }

    // Every prefix and a spread of single-byte changes of the sample table,
    // and a spread of prefixes and changes of each build's: each is a value
    // or an error, never a crash (the sanitizer stage runs this too).
    void truncatedAndCorrupted_data() { addBuildRows(false); }

    void truncatedAndCorrupted()
    {
        QFETCH(QString, directory);
        const QByteArray sample = sampleTable().bytes();
        for (qsizetype length = 0; length < sample.size(); ++length) {
            // Cutting into the table ESpec still leaves a valid table.
            const auto result = parseEncodingTable(QByteArrayView(sample).first(length));
            QCOMPARE(result.ok(), length >= sample.size() - 7);
        }
        int refused = 0;
        for (qsizetype i = 0; i < sample.size() - 7; ++i) {
            for (const char replacement : {'\0', '\x01', '\xff'}) {
                QByteArray copy = sample;
                if (copy.at(i) == replacement)
                    continue;
                copy[i] = replacement;
                refused += !parseEncodingTable(copy).ok();
            }
        }
        QVERIFY(refused > 0);

        // Each of these parses the whole table (3 MB for the recorded build),
        // so a few are enough; the sample above covers every byte.
        const QByteArray whole = decoded(directory, "encoding table");
        const auto parsed = parseEncodingTable(whole);
        VERIFY_OK(parsed);
        const qsizetype pages = whole.size() - parsed->tableEspec().size();
        const qsizetype step = whole.size() / 16;
        for (qsizetype length = 0; length < pages; length += step)
            QVERIFY(!parseEncodingTable(QByteArrayView(whole).first(length)).ok());
        for (qsizetype i = 0; i < pages; i += step) {
            QByteArray copy = whole;
            copy[i] = static_cast<char>(copy.at(i) ^ 0x40);
            QVERIFY(!parseEncodingTable(copy).ok());
        }
    }
};

QTEST_GUILESS_MAIN(TestEncodingTable)
#include "tst_encodingtable.moc"
