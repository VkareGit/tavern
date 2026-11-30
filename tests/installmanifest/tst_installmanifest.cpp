// SPDX-License-Identifier: GPL-3.0-or-later
// The install manifest parser and its tag filter, checked against the
// manifest of every build under test (tests/fixtures.h: the synthetic builds
// and any recording) and the numbers in its expected.json, the synthetic
// build's selection against the tags its generator gave each file, the
// recorded manifest against the numbers an independent reader gives
// (tools/verify_fixture_formats.py prints "IN tags=82
// entries=47342 selected=5524 unique CKeys=5497 bytes=13287983093"), and
// against small manifests built here to reach each refusal.

#include <QSet>
#include <QtTest>

#include "blte.h"
#include "fixtures.h"
#include "installmanifest.h"
#include "md5.h"
#include "syntheticgame.h"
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

void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int shift = 8 * (width - 1); shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

struct Tag {
    QByteArray name;
    quint16 type = 0;
    // Entry numbers that carry the tag.
    QList<int> entries;
};

struct Entry {
    QByteArray path;
    quint8 keyByte = 0;
    quint32 size = 0;
};

QByteArray manifestBytes(const QList<Tag> &tags, const QList<Entry> &entries, quint8 version = 1, quint8 keyLength = 16)
{
    QByteArray out("IN");
    out.append(static_cast<char>(version));
    out.append(static_cast<char>(keyLength));
    appendBe(out, quint64(tags.size()), 2);
    appendBe(out, quint64(entries.size()), 4);
    const qsizetype maskSize = (entries.size() + 7) / 8;
    for (const Tag &tag : tags) {
        out += tag.name;
        out.append('\0');
        appendBe(out, tag.type, 2);
        QByteArray mask(maskSize, '\0');
        for (const int i : tag.entries)
            mask[i / 8] = static_cast<char>(mask.at(i / 8) | (0x80 >> (i % 8)));
        out += mask;
    }
    for (const Entry &entry : entries) {
        out += entry.path;
        out.append('\0');
        out.append(QByteArray(keyLength, static_cast<char>(entry.keyByte)));
        appendBe(out, entry.size, 4);
    }
    return out;
}

QList<Tag> sampleTags()
{
    return {Tag{"OSX", 1, {0, 1, 2, 4, 8}}, Tag{"Windows", 1, {3, 5, 6, 7}}, Tag{"enUS", 3, {0, 2, 3, 8}},
            Tag{"Production", 8, {0, 1, 2, 3, 4, 5, 6, 7, 8}}};
}

QList<Entry> sampleEntries()
{
    QList<Entry> entries;
    for (int i = 0; i < 9; ++i)
        entries.append(Entry{QByteArray("dir/file") + QByteArray::number(i), quint8(i), quint32(100 + i)});
    // Two paths with the same content.
    entries[8].keyByte = 0;
    entries[8].path = "Data/\xc3\xa9t\xc3\xa9.txt"; // "été", UTF-8
    return entries;
}

// A build's install manifest, decoded.
QByteArray decodedManifest(const QString &directory)
{
    const auto build = parseBuildConfig(buildFileByRole(directory, QStringLiteral("build config")));
    if (!build)
        qFatal("the build config of %s does not parse", qPrintable(directory));
    const auto decoded = decodeBlte(buildFileByRole(directory, QStringLiteral("install manifest")),
                                    BlteExpected{*build->installEncodingKey, build->installContentKey,
                                                 build->installEncodedSize, build->installDecodedSize});
    if (!decoded)
        qFatal("the install manifest of %s does not decode: %s", qPrintable(directory), qUtf8Printable(decoded.error().message));
    return decoded->content;
}

void addBuildRows()
{
    QTest::addColumn<QString>("directory");
    for (const BuildUnderTest &build : buildsUnderTest())
        QTest::newRow(qPrintable(build.name)) << build.directory;
}

QStringList strings(std::initializer_list<const char *> list)
{
    QStringList out;
    for (const char *item : list)
        out.append(QString::fromLatin1(item));
    return out;
}

} // namespace

class TestInstallManifest : public QObject {
    Q_OBJECT

private slots:
    // Every build's manifest and selection against its expected.json.
    void everyBuildsManifest_data() { addBuildRows(); }

    void everyBuildsManifest()
    {
        QFETCH(QString, directory);
        const QByteArray data = decodedManifest(directory);
        const QJsonObject expected = buildExpected(directory).value(QLatin1String("install")).toObject();
        const auto number = [&](const char *name) { return expected.value(QLatin1String(name)).toInteger(-1); };
        const auto manifest = parseInstallManifest(data);
        VERIFY_OK(manifest);
        QCOMPARE(qint64(manifest->tags().size()), number("tags"));
        QCOMPARE(qint64(manifest->entries().size()), number("entries"));
        qsizetype entriesStart = 10;
        for (const InstallTag &tag : manifest->tags()) {
            QCOMPARE(tag.mask.size(), (manifest->entries().size() + 7) / 8);
            entriesStart += tag.name.toUtf8().size() + 1 + 2 + tag.mask.size();
        }
        QCOMPARE(qint64(entriesStart), number("entries_start"));
        QStringList selection;
        for (const QJsonValue &tag : expected.value(QLatin1String("selection_tags")).toArray())
            selection.append(tag.toString());
        const QJsonArray groups = expected.value(QLatin1String("selection_tag_groups")).toArray();
        for (qsizetype i = 0; i < selection.size(); ++i)
            QCOMPARE(qint64((*manifest->tag(selection.at(i)))->type), groups.at(i).toInteger());
        const auto selected = manifest->select(selection);
        VERIFY_OK(selected);
        QCOMPARE(qint64(selected->size()), number("selected_files"));
        QSet<QString> paths;
        QSet<QString> keys;
        quint64 bytes = 0;
        for (const qsizetype i : *selected) {
            const InstallEntry &entry = manifest->entries().at(i);
            paths.insert(entry.path);
            keys.insert(toHex(entry.contentKey));
            bytes += entry.size;
        }
        QCOMPARE(qint64(paths.size()), number("selected_files"));
        QCOMPARE(qint64(keys.size()), number("selected_unique_content_keys"));
        QCOMPARE(qint64(bytes), number("selected_bytes"));
        VERIFY_ERROR(manifest->select(strings({"OSX", "xxYY"})), ErrorKind::NotFound, "there is no tag 'xxYY'");
    }

    // The synthetic manifest's selection is the files the generator tagged
    // so (tests/synthetic/syntheticgame.cpp), the region's tag included or not.
    void syntheticSelection()
    {
        const auto &builds = tavern::test::standardBuilds();
        const auto manifest = parseInstallManifest(decodedManifest(tavern::test::standardRecording()));
        VERIFY_OK(manifest);
        QCOMPARE(manifest->tags().size(), tavern::test::standardLayout().tags.size());
        for (const tavern::test::SyntheticTag &tag : tavern::test::standardLayout().tags)
            QCOMPARE((*manifest->tag(QString::fromLatin1(tag.name)))->type, tag.type);
        for (const QList<QByteArray> &tags : QList<QList<QByteArray>>{{"OSX", "enUS", "Production"}, {"OSX", "enUS", "Production", "EU"},
                                                                       {"OSX", "deDE", "Production"}, {"Windows", "enUS", "Production"},
                                                                       {"OSX", "enUS", "Development"}}) {
            QStringList names;
            for (const QByteArray &tag : tags)
                names.append(QString::fromLatin1(tag));
            QList<qsizetype> declared;
            for (qsizetype i = 0; i < builds.base.files.size(); ++i)
                if (tavern::test::hasTags(builds.base.files.at(i), tags))
                    declared.append(i);
            const auto selected = manifest->select(names);
            VERIFY_OK(selected);
            QCOMPARE(QList<qsizetype>(selected->begin(), selected->end()), declared);
        }
        // The region's tag would leave out the files only some regions carry.
        QVERIFY(manifest->select(strings({"OSX", "enUS", "Production", "EU"}))->size()
                < manifest->select(strings({"OSX", "enUS", "Production"}))->size());
    }

    void recordedManifest()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray recorded = decodedManifest(recordedDirectory());
        QCOMPARE(recorded.size(), 4174043);
        const auto manifest = parseInstallManifest(recorded);
        VERIFY_OK(manifest);
        QCOMPARE(manifest->tags().size(), 82);
        QCOMPARE(manifest->entries().size(), 47342);
        qsizetype entriesStart = 10;
        for (const InstallTag &tag : manifest->tags()) {
            QCOMPARE(tag.mask.size(), 5918);
            entriesStart += tag.name.toUtf8().size() + 1 + 2 + tag.mask.size();
        }
        QCOMPARE(entriesStart, 485996);
        const auto type = [&](const char *name) { return (*manifest->tag(QString::fromLatin1(name)))->type; };
        QCOMPARE(type("OSX"), quint16(1));
        QCOMPARE(type("EU"), quint16(2));
        QCOMPARE(type("enUS"), quint16(3));
        QCOMPARE(type("astc"), quint16(4));
        QCOMPARE(type("Production"), quint16(8));
    }

    // Acceptance criterion 2: OSX + enUS + Production gives 5 524 entries.
    void recordedSelection()
    {
        TAVERN_REQUIRE_RECORDING();
        const auto manifest = parseInstallManifest(decodedManifest(recordedDirectory()));
        VERIFY_OK(manifest);
        const auto selected = manifest->select(strings({"OSX", "enUS", "Production"}));
        VERIFY_OK(selected);
        QCOMPARE(selected->size(), 5524);
        QSet<QString> paths;
        QSet<QString> keys;
        quint64 bytes = 0;
        for (const qsizetype i : *selected) {
            const InstallEntry &entry = manifest->entries().at(i);
            paths.insert(entry.path);
            keys.insert(toHex(entry.contentKey));
            bytes += entry.size;
        }
        QCOMPARE(paths.size(), 5524);
        QCOMPARE(keys.size(), 5497);
        QCOMPARE(bytes, quint64(13287983093));

        // The raw AND of the three masks has two more bits, past the list.
        const QByteArray &osx = (*manifest->tag(u"OSX"))->mask;
        const QByteArray &enus = (*manifest->tag(u"enUS"))->mask;
        const QByteArray &production = (*manifest->tag(u"Production"))->mask;
        qsizetype raw = 0;
        QList<qsizetype> beyond;
        for (qsizetype byte = 0; byte < osx.size(); ++byte) {
            const auto bits = quint8(osx.at(byte) & enus.at(byte) & production.at(byte));
            for (int bit = 0; bit < 8; ++bit) {
                if (!(bits & (0x80 >> bit)))
                    continue;
                ++raw;
                if (byte * 8 + bit >= 47342)
                    beyond.append(byte * 8 + bit);
            }
        }
        QCOMPARE(raw, 5526);
        QCOMPARE(beyond, (QList<qsizetype>{47342, 47343}));
        // covers() reads the mask as stored; only select() knows where the
        // list ends.
        QVERIFY((*manifest->tag(u"OSX"))->covers(47343));
        QVERIFY(!(*manifest->tag(u"OSX"))->covers(47344));

        // The region's tag is not part of the selection: it would leave 5 485.
        const auto withRegion = manifest->select(strings({"OSX", "enUS", "Production", "EU"}));
        VERIFY_OK(withRegion);
        QCOMPARE(withRegion->size(), 5485);
        VERIFY_ERROR(manifest->select(strings({"OSX", "xxYY"})), ErrorKind::NotFound, "there is no tag 'xxYY'");
    }

    void sampleManifest()
    {
        const auto manifest = parseInstallManifest(manifestBytes(sampleTags(), sampleEntries()));
        VERIFY_OK(manifest);
        QCOMPARE(manifest->entries().size(), 9);
        QCOMPARE(manifest->entries().at(8).path, QStringLiteral("Data/été.txt"));
        QCOMPARE(manifest->entries().at(8).contentKey, manifest->entries().at(0).contentKey);
        QCOMPARE(manifest->entries().at(3).size, 103u);
        QCOMPARE(*manifest->select(strings({"OSX", "enUS", "Production"})), (QList<qsizetype>{0, 2, 8}));
        QCOMPARE(*manifest->select(strings({"Windows", "enUS"})), (QList<qsizetype>{3}));
        QCOMPARE(manifest->select({})->size(), 9);
        const InstallTag *osx = *manifest->tag(u"OSX");
        QVERIFY(osx->covers(0));
        QVERIFY(!osx->covers(3));
        QVERIFY(!osx->covers(-1));
        QVERIFY(!osx->covers(16));

        // A name given twice is only an error when it is asked for.
        QList<Tag> twice = sampleTags();
        twice.append(Tag{"enUS", 3, {1}});
        const auto duplicated = parseInstallManifest(manifestBytes(twice, sampleEntries()));
        VERIFY_OK(duplicated);
        VERIFY_OK(duplicated->select(strings({"OSX", "Production"})));
        VERIFY_ERROR(duplicated->select(strings({"OSX", "enUS"})), ErrorKind::Ambiguous, "'enUS' is given more than once");

        // No entries and no tags at all is a valid, empty manifest.
        const auto empty = parseInstallManifest(manifestBytes({}, {}));
        VERIFY_OK(empty);
        QCOMPARE(empty->entries().size(), 0);
    }

    void refusals()
    {
        const QByteArray good = manifestBytes(sampleTags(), sampleEntries());
        VERIFY_ERROR(parseInstallManifest(QByteArray()), ErrorKind::Malformed, "shorter than its 10-byte header");
        QByteArray magic = good;
        magic[0] = 'X';
        VERIFY_ERROR(parseInstallManifest(magic), ErrorKind::Malformed, "does not start with 'IN'");
        VERIFY_ERROR(parseInstallManifest(manifestBytes(sampleTags(), sampleEntries(), 2)), ErrorKind::Unsupported, "version 2");
        VERIFY_ERROR(parseInstallManifest(manifestBytes(sampleTags(), sampleEntries(), 1, 9)), ErrorKind::Unsupported,
                     "key length 9");
        VERIFY_ERROR(parseInstallManifest(good + 'x'), ErrorKind::Malformed, "1 bytes follow the last entry");

        // Counts that promise more than there is.
        // (One tag too many can still parse: the format has no checksum, and
        // the entries then read differently. Two hundred cannot.)
        QByteArray moreTags = good;
        moreTags[5] = static_cast<char>(200);
        VERIFY_ERROR(parseInstallManifest(moreTags), ErrorKind::Malformed, "of 200 runs past");
        QByteArray moreEntries = good;
        moreEntries[9] = 10; // ten entries: the masks are still two bytes, the tenth entry is missing
        VERIFY_ERROR(parseInstallManifest(moreEntries), ErrorKind::Malformed, "entry 9 of 10 runs past");
        QByteArray hugeCount = good;
        hugeCount[6] = '\xff';
        hugeCount[7] = '\xff';
        hugeCount[8] = '\xff';
        hugeCount[9] = '\xff';
        VERIFY_ERROR(parseInstallManifest(hugeCount), ErrorKind::Malformed, "tag 0 of 4 runs past");

        // Invalid UTF-8 in a tag name and in a path.
        QList<Tag> badTag = sampleTags();
        badTag[1].name = "Win\xff";
        VERIFY_ERROR(parseInstallManifest(manifestBytes(badTag, sampleEntries())), ErrorKind::Malformed,
                     "name of tag 1 is not valid UTF-8");
        // A leading byte-order mark stays part of the path, so the path is
        // not the same as the one without it.
        QList<Entry> bom = sampleEntries();
        bom[1].path = "\xef\xbb\xbf" + sampleEntries()[0].path;
        const auto withBom = parseInstallManifest(manifestBytes(sampleTags(), bom));
        VERIFY_OK(withBom);
        QCOMPARE(withBom->entries().at(1).path.toUtf8(), bom[1].path);
        QVERIFY(withBom->entries().at(1).path != withBom->entries().at(0).path);
        // Overlong and surrogate encodings are not UTF-8.
        for (const QByteArray &invalid : {QByteArray("\xc0\xaf"), QByteArray("\xed\xa0\x80")}) {
            QList<Entry> bad = sampleEntries();
            bad[2].path = "dir" + invalid;
            VERIFY_ERROR(parseInstallManifest(manifestBytes(sampleTags(), bad)), ErrorKind::Malformed, "path of entry 2");
        }
        QList<Entry> badPath = sampleEntries();
        badPath[4].path = "dir/\xc3(";
        VERIFY_ERROR(parseInstallManifest(manifestBytes(sampleTags(), badPath)), ErrorKind::Malformed,
                     "path of entry 4 is not valid UTF-8");
    }

    // Every prefix of the sample, and a spread of prefixes of each build's
    // manifest: an error each, never a crash.
    void truncated_data() { addBuildRows(); }

    void truncated()
    {
        QFETCH(QString, directory);
        const QByteArray good = manifestBytes(sampleTags(), sampleEntries());
        for (qsizetype length = 0; length < good.size(); ++length)
            QVERIFY(!parseInstallManifest(QByteArrayView(good).first(length)).ok());
        for (qsizetype i = 0; i < good.size(); ++i) {
            for (const char replacement : {'\0', '\x01', '\xff'}) {
                QByteArray copy = good;
                copy[i] = replacement;
                // A value or an error; the point is that nothing crashes.
                const auto result = parseInstallManifest(copy);
                if (result)
                    QVERIFY(result->entries().size() <= 9);
            }
        }
        const QByteArray whole = decodedManifest(directory);
        const qsizetype step = whole.size() / 97;
        for (qsizetype length = 0; length < whole.size(); length += step)
            QVERIFY(!parseInstallManifest(QByteArrayView(whole).first(length)).ok());
    }
};

QTEST_GUILESS_MAIN(TestInstallManifest)
#include "tst_installmanifest.moc"
