// SPDX-License-Identifier: GPL-3.0-or-later
// The install plan and `tavern plan`, checked offline. On the synthetic
// build (tests/synthetic): the files the plan puts in the game directory
// must be exactly the targets the generator declared for each file it made,
// path for path, size for size, content key for content key, and the files
// it leaves out exactly the ones declared left out. On the recorded build,
// when it is present (tests/fixtures.h), against the reference install: the
// plan's files must be exactly the Blizzard part of its file list
// (bin/reference-manifest; 5 390 paths, 5 387 with Blizzard's bytes and
// three DLLs changed by the earlier launcher), and the rest of the
// reference install exactly the 17 files that do not come from Blizzard.
// The numbers are those of tools/compare_install.py ("manifest
// selected=5524 unique_keys=5497 mapped=5390 dropped=134"). Also the mapping
// rules one by one, every build against its expected.json, and every step
// of the plan refusing a tampered input.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QtTest>

#include "archiveindex.h"
#include "blte.h"
#include "bpsv.h"
#include "commandline.h"
#include "encodingtable.h"
#include "fixtures.h"
#include "installmanifest.h"
#include "installlayout.h"
#include "installplan.h"
#include "md5.h"
#include "syntheticgame.h"
#include "tactconfig.h"
#include "tactsource.h"
#include "versionservice.h"

using namespace tavern;
using tavern::test::BuildUnderTest;
using tavern::test::buildsUnderTest;
using tavern::test::recordedDirectory;
using tavern::test::standardBuilds;
using tavern::test::standardRecording;

namespace {

#define VERIFY_OK(result) QVERIFY2((result).ok(), (result).ok() ? "" : qPrintable((result).error().message))

#define VERIFY_ERROR(result, errorKind, needle)                                                                   \
    do {                                                                                                         \
        const auto &verifyResult = (result);                                                                     \
        QVERIFY2(!verifyResult.ok(), "expected an error");                                                       \
        QVERIFY2(verifyResult.error().kind == (errorKind), qPrintable(verifyResult.error().message));            \
        QVERIFY2(verifyResult.error().message.contains(QLatin1String(needle)), qPrintable(verifyResult.error().message)); \
    } while (false)

struct ReferenceFile {
    QString md5;
    quint64 size = 0;
};

// The reference install's file list (bin/reference-manifest):
// "<md5>\t<size>\t<path>" per file.
QHash<QString, ReferenceFile> referenceManifest()
{
    QFile file(tavern::test::referenceManifestPath());
    if (!file.open(QIODevice::ReadOnly))
        qFatal("cannot read the reference manifest");
    QHash<QString, ReferenceFile> files;
    const QList<QByteArray> lines = file.readAll().split('\n');
    for (const QByteArray &line : lines) {
        if (line.isEmpty())
            continue;
        const QList<QByteArray> fields = line.split('\t');
        if (fields.size() != 3)
            qFatal("bad reference manifest line: %s", line.constData());
        files.insert(QString::fromUtf8(fields.at(2)), ReferenceFile{QString::fromLatin1(fields.at(0)), fields.at(1).toULongLong()});
    }
    return files;
}

// The three DLLs the earlier launcher changed: Blizzard's MD5 (the
// content key) and the MD5 after the earlier launcher's change.
struct ChangedDll {
    const char *path;
    const char *blizzard;
    const char *changed;
};
constexpr ChangedDll changedDlls[] = {
    {"Bin/Hearthstone_Data/Managed/System.dll", "8fc0eaf3f2f8b9bdfffe555543b3ceb7", "d7712bd1bcfadf661abf32616b1d4a3b"},
    {"Bin/Hearthstone_Data/Managed/blizzard.bgsclient.dll", "a37b625c593befbb69c379dbc4b9d5e0", "6006b8ed5d81fa0f0a743febb112343a"},
    {"Bin/Hearthstone_Data/Managed/mscorlib.dll", "a7fe39b6d297dbd7ba8bcb39a33929e7", "9ce501613f4d7cc2e52d9912c054c7dc"},
};

// The 17 files that do not come from Blizzard: the Unity player, the stand-ins, the icon, the
// client config and the earlier launcher's records.
const QStringList addedFiles = {
    QStringLiteral(".ngdp-installed.json"),
    QStringLiteral(".unity"),
    QStringLiteral("Bin/Hearthstone.x86_64"),
    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/etc/mono/config"),
    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libMonoPosixHelper.so"),
    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libNativeApiMac.so"),
    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libcommerce_http_client.so"),
    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libmono-native.so"),
    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libmonobdwgc-2.0.so"),
    QStringLiteral("Bin/Hearthstone_Data/Plugins/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.so"),
    QStringLiteral("Bin/Hearthstone_Data/Plugins/libNativeApiMac.so"),
    QStringLiteral("Bin/Hearthstone_Data/Plugins/libOSXWindowManagement.so"),
    QStringLiteral("Bin/Hearthstone_Data/Plugins/libblz_commerce_sdk_plugin.so"),
    QStringLiteral("Bin/Hearthstone_Data/Plugins/libcommerce_http_client.so"),
    QStringLiteral("Bin/Hearthstone_Data/Resources/UnityPlayer.png"),
    QStringLiteral("Bin/UnityPlayer.so"),
    QStringLiteral("client.config"),
};

// A recorded build with one object changed by one byte, to see each step
// of the plan refuse it.
class TamperingSource final : public TactSource {
public:
    enum class Target { Versions, Cdns, Object };

    TamperingSource(const QString &directory, Target target, TactObject kind = TactObject::BuildConfig)
        : m_inner(directory), m_target(target), m_kind(kind)
    {
    }

    Result<QByteArray> patchTable(QStringView name) override
    {
        auto data = m_inner.patchTable(name);
        if (data && ((m_target == Target::Versions && name == u"versions") || (m_target == Target::Cdns && name == u"cdns")))
            data->replace("eu|", "EU|");
        return data;
    }

    Result<QByteArray> object(TactObject kind, const Md5 &key) override
    {
        auto data = m_inner.object(kind, key);
        if (data && m_target == Target::Object && kind == m_kind)
            (*data)[data->size() - 1] = static_cast<char>(data->at(data->size() - 1) ^ 1);
        return data;
    }

    Result<QByteArray> archiveRange(const Md5 &archive, quint64 offset, quint64 size) override
    {
        return m_inner.archiveRange(archive, offset, size);
    }

private:
    RecordedSource m_inner;
    Target m_target;
    TactObject m_kind;
};

struct Run {
    int status = -1;
    QString out;
    QString err;
};

Run run(const QStringList &arguments)
{
    Run result;
    QTextStream out(&result.out);
    QTextStream err(&result.err);
    result.status = runCommandLine(arguments, out, err);
    out.flush();
    err.flush();
    return result;
}

QStringList planArguments(const QString &directory)
{
    return {QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"), QStringLiteral("--locale"),
            QStringLiteral("enUS"), QStringLiteral("--fixtures"), directory};
}

// What the generator declared for the standard build's selected files
// (tests/synthetic/syntheticgame.cpp): the targets of the kept ones, sorted,
// and the counts per rule.
struct Declared {
    QStringList targets;
    QHash<QString, QByteArray> sourceOf;
    QHash<QString, qsizetype> rules;
    qsizetype kept = 0, dropped = 0;
    quint64 keptBytes = 0, droppedBytes = 0;
    QSet<QString> keys;
};

Declared declared()
{
    const auto &builds = standardBuilds();
    Declared out;
    for (const tavern::test::SyntheticFile &file : builds.game.files) {
        if (!builds.game.rules.contains(file.path))
            continue;
        const QString target = builds.game.targets.value(file.path);
        ++out.rules[QString::fromLatin1(builds.game.rules.value(file.path))];
        out.keys.insert(toHex(md5Of(file.content)));
        if (target.isEmpty()) {
            ++out.dropped;
            out.droppedBytes += quint64(file.content.size());
        } else {
            ++out.kept;
            out.keptBytes += quint64(file.content.size());
            out.targets.append(target);
            out.sourceOf.insert(target, file.path);
        }
    }
    out.targets.sort();
    return out;
}

} // namespace

class TestPlan : public QObject {
    Q_OBJECT

private slots:
    void layoutRules_data()
    {
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("target");
        QTest::addColumn<int>("rule");
        const auto row = [](const char *source, const char *target, InstallRule rule) {
            QTest::newRow(source) << QString::fromUtf8(source) << QString::fromUtf8(target) << int(rule);
        };
        row("Hearthstone.app/Contents/Resources/Data/Managed/mscorlib.dll", "Bin/Hearthstone_Data/Managed/mscorlib.dll",
            InstallRule::GameData);
        row("Hearthstone.app/Contents/Resources/Data/a/b/c.assets", "Bin/Hearthstone_Data/a/b/c.assets", InstallRule::GameData);
        row("Hearthstone.app/Contents/Resources/PlayerIcon.icns", "Bin/Hearthstone_Data/Resources/PlayerIcon.icns",
            InstallRule::PlayerIcon);
        row("Hearthstone.app/Contents/Resources/PlayerIcon.icns.bak", "", InstallRule::DropAppShell);
        row("Hearthstone.app/Contents/Resources/Data", "", InstallRule::DropAppShell);
        row("Hearthstone.app/Contents/Resources/data/x", "", InstallRule::DropAppShell);
        row("Hearthstone.app/Contents/PlugIns/NativeApiMac.bundle/Contents/Info.plist", "", InstallRule::DropAppShell);
        row("Hearthstone Beta Launcher.app/Contents/PkgInfo", "", InstallRule::DropBetaLauncher);
        row("Data/OSX/initial_base_global-9e6dc49e-prefab-0.unity3d", "Data/OSX/initial_base_global-9e6dc49e-prefab-0.unity3d",
            InstallRule::SamePath);
        row("BlizzardBrowser/BlizzardBrowser.app/Contents/PkgInfo", "BlizzardBrowser/BlizzardBrowser.app/Contents/PkgInfo",
            InstallRule::SamePath);
        row("hearthstone.app/Contents/Resources/Data/x", "hearthstone.app/Contents/Resources/Data/x", InstallRule::SamePath);
        row("Strings/enUS/GLOBAL.txt", "Strings/enUS/GLOBAL.txt", InstallRule::SamePath);
    }

    void layoutRules()
    {
        QFETCH(QString, source);
        QFETCH(QString, target);
        QFETCH(int, rule);
        const auto mapped = installTarget(source);
        VERIFY_OK(mapped);
        QCOMPARE(mapped->path, target);
        QCOMPARE(int(mapped->rule), rule);
        QCOMPARE(mapped->dropped(), target.isEmpty());
    }

    void unsafePaths_data()
    {
        QTest::addColumn<QString>("source");
        QTest::newRow("empty") << QString();
        QTest::newRow("absolute") << QStringLiteral("/etc/passwd");
        QTest::newRow("parent") << QStringLiteral("Data/../../x");
        QTest::newRow("parent through data") << QStringLiteral("Hearthstone.app/Contents/Resources/Data/../../../../x");
        QTest::newRow("only parent") << QStringLiteral("..");
        QTest::newRow("dot") << QStringLiteral("Data/./x");
        QTest::newRow("empty segment") << QStringLiteral("Data//x");
        QTest::newRow("trailing slash") << QStringLiteral("Hearthstone.app/Contents/Resources/Data/");
        QTest::newRow("newline") << QStringLiteral("Data/x\ny");
        QTest::newRow("delete") << QStringLiteral("Data/x\x7fy");
    }

    void unsafePaths()
    {
        QFETCH(QString, source);
        QVERIFY(!isSafeRelativePath(source));
        VERIFY_ERROR(installTarget(source), ErrorKind::Malformed, "not a safe relative path");
    }

    // Every build under test (tests/fixtures.h): the two synthetic builds,
    // whose expected.json the generator declared and
    // tools/verify_fixture_formats.py measured again (tests/generator), and
    // every recording present, each directory bin/record-fixtures wrote,
    // found rather than named, with the expected.json that script measured
    // with its own reading of the formats. Every parser of the engine reads
    // the build's files and the plan is made from them; what they find must
    // be what that file says.
    void everyRecordedBuild_data()
    {
        QTest::addColumn<QString>("directory");
        for (const BuildUnderTest &build : buildsUnderTest())
            QTest::newRow(qPrintable(build.name)) << build.directory;
    }

    void everyRecordedBuild()
    {
        QFETCH(QString, directory);
        QFile expectedFile(directory + QStringLiteral("/expected.json"));
        QVERIFY2(expectedFile.open(QIODevice::ReadOnly),
                 qPrintable(directory + QStringLiteral(" has no expected.json; write it with "
                                                       "tools/verify_fixture_formats.py --write-expected and review it")));
        const QJsonObject expected = QJsonDocument::fromJson(expectedFile.readAll()).object();
        // Measured by the independent reader (a recording), or declared by
        // the generator and measured by that reader in tests/generator.
        const QString writer = expected.value("generated_by").toString();
        QVERIFY2(writer == QLatin1String("tools/verify_fixture_formats.py") || writer == QLatin1String(tavern::test::syntheticGenerator),
                 qPrintable(writer));
        const QString region = expected.value("region").toString();
        const auto number = [](const QJsonValue &value) { return quint64(value.toInteger(-1)); };
        RecordedSource source(directory);

        // The patch service's two tables and the region's rows.
        const auto versionsBytes = source.patchTable(u"versions");
        const auto cdnsBytes = source.patchTable(u"cdns");
        VERIFY_OK(versionsBytes);
        VERIFY_OK(cdnsBytes);
        const auto versions = parseBpsv(*versionsBytes);
        const auto cdns = parseBpsv(*cdnsBytes);
        VERIFY_OK(versions);
        VERIFY_OK(cdns);
        QCOMPARE(quint64(versions->rows.size()), number(expected.value("versions_rows")));
        QCOMPARE(quint64(cdns->rows.size()), number(expected.value("cdns_rows")));
        const auto version = findVersion(*versions, region);
        VERIFY_OK(version);
        QCOMPARE(version->versionsName, expected.value("version").toString());
        QCOMPARE(quint64(version->buildId), number(expected.value("build_id")));
        QCOMPARE(toHex(version->buildConfig), expected.value("build_config").toString());
        QCOMPARE(toHex(version->cdnConfig), expected.value("cdn_config").toString());
        const auto cdn = findCdn(*cdns, region);
        VERIFY_OK(cdn);
        QCOMPARE(QJsonArray::fromStringList(cdn->hosts), expected.value("cdn_hosts").toArray());
        QCOMPARE(cdn->path, expected.value("cdn_path").toString());

        // The two configs.
        const auto buildBytes = source.object(TactObject::BuildConfig, version->buildConfig);
        const auto cdnBytes = source.object(TactObject::CdnConfig, version->cdnConfig);
        VERIFY_OK(buildBytes);
        VERIFY_OK(cdnBytes);
        const auto buildConfig = readBuildConfig(*buildBytes, version->buildConfig);
        const auto cdnConfig = readCdnConfig(*cdnBytes, version->cdnConfig);
        VERIFY_OK(buildConfig);
        VERIFY_OK(cdnConfig);
        QCOMPARE(quint64(cdnConfig->archives.size()), number(expected.value("archives")));
        QCOMPARE(toHex(cdnConfig->archives.last()), expected.value("last_archive").toString());
        QCOMPARE(quint64(cdnConfig->patchArchives.size()), number(expected.value("patch_archives")));

        // The encoding table and the install manifest, through BLTE.
        const auto encodingBlob = source.object(TactObject::EncodingTable, buildConfig->encoding.encodingKey);
        VERIFY_OK(encodingBlob);
        const auto encodingObject = decodeBlte(*encodingBlob, BlteExpected{buildConfig->encoding.encodingKey,
                                                                           buildConfig->encoding.contentKey,
                                                                           buildConfig->encodingEncodedSize,
                                                                           buildConfig->encodingDecodedSize});
        VERIFY_OK(encodingObject);
        QCOMPARE(quint64(encodingObject->content.size()), number(expected.value("encoding_bytes")));
        QString modes;
        for (const BlteChunk &chunk : encodingObject->chunks)
            modes += QLatin1Char(chunk.mode);
        QCOMPARE(modes, expected.value("encoding_blte_modes").toString());
        const auto encoding = parseEncodingTable(encodingObject->content);
        VERIFY_OK(encoding);
        const QJsonObject en = expected.value("encoding").toObject();
        QCOMPARE(quint64(encoding->contentCount()), number(en.value("content_keys")));
        QCOMPARE(quint64(encoding->encodedCount()), number(en.value("encoded_keys")));
        QCOMPARE(quint64(encoding->contentPageCount()), number(en.value("content_pages")));
        QCOMPARE(quint64(encoding->encodedPageCount()), number(en.value("encoded_pages")));
        QCOMPARE(quint64(encoding->especs().size()), number(en.value("especs")));
        QCOMPARE(QString::fromLatin1(encoding->tableEspec()), en.value("file_espec").toString());
        QCOMPARE(toHex(encoding->contentAt(0).contentKey), en.value("content_key_min").toString());
        QCOMPARE(toHex(encoding->contentAt(encoding->contentCount() - 1).contentKey), en.value("content_key_max").toString());
        QCOMPARE(toHex(encoding->encodedObjects().first().encodingKey), en.value("encoded_key_min").toString());
        QCOMPARE(toHex(encoding->encodedObjects().last().encodingKey), en.value("encoded_key_max").toString());

        QVERIFY(buildConfig->installEncodingKey.has_value());
        const auto installBlob = source.object(TactObject::InstallManifest, *buildConfig->installEncodingKey);
        VERIFY_OK(installBlob);
        const auto installObject = decodeBlte(*installBlob, BlteExpected{*buildConfig->installEncodingKey,
                                                                         buildConfig->installContentKey,
                                                                         buildConfig->installEncodedSize,
                                                                         buildConfig->installDecodedSize});
        VERIFY_OK(installObject);
        QCOMPARE(quint64(installObject->content.size()), number(expected.value("install_bytes")));
        const auto manifest = parseInstallManifest(installObject->content);
        VERIFY_OK(manifest);
        const QJsonObject in = expected.value("install").toObject();
        QCOMPARE(quint64(manifest->tags().size()), number(in.value("tags")));
        QCOMPARE(quint64(manifest->entries().size()), number(in.value("entries")));
        QStringList selection;
        for (const QJsonValue &tag : in.value("selection_tags").toArray())
            selection.append(tag.toString());
        const auto selected = manifest->select(selection);
        VERIFY_OK(selected);
        QCOMPARE(quint64(selected->size()), number(in.value("selected_files")));
        QSet<QString> selectedKeys;
        quint64 selectedBytes = 0;
        for (const qsizetype entry : *selected) {
            selectedKeys.insert(toHex(manifest->entries().at(entry).contentKey));
            selectedBytes += manifest->entries().at(entry).size;
        }
        QCOMPARE(quint64(selectedKeys.size()), number(in.value("selected_unique_content_keys")));
        QCOMPARE(selectedBytes, number(in.value("selected_bytes")));

        // Every recorded archive index.
        const QJsonObject indexes = expected.value("archive_indexes").toObject();
        QVERIFY(!indexes.isEmpty());
        for (auto it = indexes.begin(); it != indexes.end(); ++it) {
            const auto key = md5FromHex(it.key().left(32));
            QVERIFY(key.has_value());
            const auto bytes = source.object(TactObject::ArchiveIndex, *key);
            VERIFY_OK(bytes);
            const auto index = parseArchiveIndex(*bytes, *key);
            VERIFY_OK(index);
            const QJsonObject numbers = it.value().toObject();
            QCOMPARE(quint64(index->entries().size()), number(numbers.value("entries")));
            QCOMPARE(quint64(index->blockCount()), number(numbers.value("blocks")));
            const QJsonArray first = numbers.value("first").toArray(), last = numbers.value("last").toArray();
            QCOMPARE(toHex(index->entries().first().encodingKey), first.at(0).toString());
            QCOMPARE(toHex(index->entries().last().encodingKey), last.at(0).toString());
            QCOMPARE(quint64(index->entries().first().size), number(first.at(1)));
            QCOMPARE(quint64(index->entries().first().offset), number(first.at(2)));
        }

        // Every recorded object of a selected file decodes to its bytes.
        const QJsonObject objects = expected.value("objects").toObject();
        QFile indexFile(directory + QStringLiteral("/index.json"));
        QVERIFY(indexFile.open(QIODevice::ReadOnly));
        QHash<QString, QJsonObject> records;
        for (const QJsonValue &value : QJsonDocument::fromJson(indexFile.readAll()).object().value("files").toArray())
            records.insert(value.toObject().value("file").toString(), value.toObject());
        for (auto it = objects.begin(); it != objects.end(); ++it) {
            QFile file(directory + QLatin1Char('/') + it.key());
            QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(it.key()));
            const QJsonObject record = records.value(it.key());
            const auto encodingKey = md5FromHex(record.value("encoding_key").toString());
            QVERIFY(encodingKey.has_value());
            const auto object = decodeBlte(file.readAll(), BlteExpected{*encodingKey, {}, {}, {}});
            VERIFY_OK(object);
            QCOMPARE(quint64(object->content.size()), number(it.value().toObject().value("decoded_bytes")));
            QCOMPARE(toHex(md5Of(object->content)), it.value().toObject().value("decoded_md5").toString());
        }

        // The plan, from the same source, agrees with the selection.
        const auto plan = planInstall(source, PlanRequest{region, QStringLiteral("enUS")});
        VERIFY_OK(plan);
        QCOMPARE(plan->version.versionsName, expected.value("version").toString());
        QCOMPARE(plan->tags, selection);
        QCOMPARE(quint64(plan->manifestEntries), number(in.value("entries")));
        QCOMPARE(quint64(plan->selectedEntries), number(in.value("selected_files")));
        QCOMPARE(plan->installBytes() + plan->droppedBytes(), number(in.value("selected_bytes")));
        QCOMPARE(quint64(plan->files.size() + plan->dropped.size()), number(in.value("selected_files")));
        QCOMPARE(quint64(plan->cdnConfig.archives.size()), number(expected.value("archives")));
    }

    // The synthetic build's plan is what the generator declared for each
    // file: the kept ones at their targets, the others left out, by the
    // rule declared.
    void syntheticPlan()
    {
        const Declared want = declared();
        const auto &builds = standardBuilds();
        RecordedSource source(standardRecording());
        const auto plan = planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
        VERIFY_OK(plan);
        QCOMPARE(plan->version.versionsName, builds.game.versionsName);
        QCOMPARE(plan->version.buildId, builds.game.buildId);
        QCOMPARE(plan->tags, (QStringList{QStringLiteral("OSX"), QStringLiteral("enUS"), QStringLiteral("Production")}));
        QCOMPARE(plan->manifestEntries, builds.game.files.size());
        QCOMPARE(plan->selectedEntries, want.kept + want.dropped);
        QCOMPARE(plan->files.size(), want.kept);
        QCOMPARE(plan->dropped.size(), want.dropped);
        QCOMPARE(plan->installBytes(), want.keptBytes);
        QCOMPARE(plan->droppedBytes(), want.droppedBytes);
        QCOMPARE(plan->cdnConfig.archives, builds.base.archiveList);
        QSet<QString> keys;
        QStringList targets;
        QHash<QString, qsizetype> rules;
        for (const PlannedFile &file : plan->files) {
            keys.insert(toHex(file.contentKey));
            targets.append(file.path);
            ++rules[installRuleName(file.rule)];
            QVERIFY(isSafeRelativePath(file.path));
            QVERIFY(file.encodedSize.has_value());
            // Path for path, size and key for the declared file.
            const QByteArray source = want.sourceOf.value(file.path);
            QVERIFY2(!source.isEmpty(), qPrintable(file.path));
            QCOMPARE(file.source, QString::fromUtf8(source));
            for (const tavern::test::SyntheticFile &made : builds.game.files)
                if (made.path == source) {
                    QCOMPARE(file.contentKey, md5Of(made.content));
                    QCOMPARE(file.size, quint64(made.content.size()));
                }
        }
        for (const DroppedEntry &entry : plan->dropped) {
            keys.insert(toHex(entry.contentKey));
            ++rules[installRuleName(entry.rule)];
            QVERIFY2(builds.game.targets.value(entry.source.toUtf8(), QStringLiteral("not declared")).isEmpty(), qPrintable(entry.source));
        }
        // Sorted and distinct: exactly the declared targets.
        QCOMPARE(targets, want.targets);
        QCOMPARE(keys, want.keys);
        QCOMPARE(rules, want.rules);
        // Every rule is there at least once.
        QCOMPARE(rules.size(), 5);
    }

    void recordedPlan()
    {
        TAVERN_REQUIRE_RECORDING();
        RecordedSource source(recordedDirectory());
        const auto plan = planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
        VERIFY_OK(plan);
        QCOMPARE(plan->version.versionsName, QStringLiteral("37.0.2.256589.255790"));
        QCOMPARE(plan->version.buildId, 256589u);
        QCOMPARE(plan->tags, (QStringList{QStringLiteral("OSX"), QStringLiteral("enUS"), QStringLiteral("Production")}));
        QCOMPARE(plan->manifestEntries, 47342);
        QCOMPARE(plan->selectedEntries, 5524);
        QCOMPARE(plan->files.size(), 5390);
        QCOMPARE(plan->dropped.size(), 134);
        QCOMPARE(plan->installBytes(), quint64(13197253491));
        QCOMPARE(plan->droppedBytes(), quint64(90729602));
        QCOMPARE(plan->installBytes() + plan->droppedBytes(), quint64(13287983093));
        QCOMPARE(plan->cdnConfig.archives.size(), 97);
        QSet<QString> keys;
        for (const PlannedFile &file : plan->files)
            keys.insert(toHex(file.contentKey));
        for (const DroppedEntry &entry : plan->dropped)
            keys.insert(toHex(entry.contentKey));
        QCOMPARE(keys.size(), 5497);

        // Sorted, distinct, safe targets; every file has a known BLTE size.
        for (qsizetype i = 1; i < plan->files.size(); ++i)
            QVERIFY(plan->files.at(i - 1).path < plan->files.at(i).path);
        int rules[5] = {};
        for (const PlannedFile &file : plan->files) {
            QVERIFY(isSafeRelativePath(file.path));
            QVERIFY(file.encodedSize.has_value());
            ++rules[int(file.rule)];
        }
        for (const DroppedEntry &entry : plan->dropped)
            ++rules[int(entry.rule)];
        // 210, 1, 5 179 kept; 81 and 53 left out (tools/compare_install.py).
        QCOMPARE(rules[int(InstallRule::GameData)], 210);
        QCOMPARE(rules[int(InstallRule::PlayerIcon)], 1);
        QCOMPARE(rules[int(InstallRule::SamePath)], 5179);
        QCOMPARE(rules[int(InstallRule::DropAppShell)], 81);
        QCOMPARE(rules[int(InstallRule::DropBetaLauncher)], 53);
    }

    // Acceptance criterion 2: the plan's files are the Blizzard part of the
    // reference install, path for path, size for size, MD5 for MD5 (the
    // three changed DLLs by their known before and after values).
    void planMatchesReferenceInstall()
    {
        TAVERN_REQUIRE_REFERENCE_MANIFEST();
        RecordedSource source(recordedDirectory());
        const auto plan = planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
        VERIFY_OK(plan);
        const QHash<QString, ReferenceFile> reference = referenceManifest();
        QCOMPARE(reference.size(), 5407);

        QHash<QString, const ChangedDll *> changed;
        for (const ChangedDll &dll : changedDlls)
            changed.insert(QString::fromLatin1(dll.path), &dll);
        qsizetype unchanged = 0;
        quint64 unchangedBytes = 0;
        qsizetype modified = 0;
        quint64 modifiedBytes = 0;
        QSet<QString> planned;
        for (const PlannedFile &file : plan->files) {
            planned.insert(file.path);
            const auto found = reference.constFind(file.path);
            QVERIFY2(found != reference.cend(), qPrintable(file.path));
            QCOMPARE(found->size, file.size);
            if (found->md5 == toHex(file.contentKey)) {
                ++unchanged;
                unchangedBytes += file.size;
                continue;
            }
            const ChangedDll *dll = changed.value(file.path);
            QVERIFY2(dll, qPrintable(file.path));
            QCOMPARE(toHex(file.contentKey), QString::fromLatin1(dll->blizzard));
            QCOMPARE(found->md5, QString::fromLatin1(dll->changed));
            ++modified;
            modifiedBytes += file.size;
        }
        // Blizzard's bytes, and the three changed DLLs.
        QCOMPARE(unchanged, 5387);
        QCOMPARE(unchangedBytes, quint64(13190894451));
        QCOMPARE(modified, 3);
        QCOMPARE(modifiedBytes, quint64(6359040));

        // Group C: what the reference has beyond the plan is exactly the 17
        // files added for Linux.
        QStringList extra;
        quint64 extraBytes = 0;
        for (auto it = reference.cbegin(); it != reference.cend(); ++it) {
            if (!planned.contains(it.key())) {
                extra.append(it.key());
                extraBytes += it->size;
            }
        }
        extra.sort();
        QStringList expected = addedFiles;
        expected.sort();
        QCOMPARE(extra, expected);
        QCOMPARE(extraBytes, quint64(51492285));
    }

    // Each input of the plan, changed by one byte, is refused.
    void tamperedInputs_data()
    {
        QTest::addColumn<QString>("directory");
        QTest::addColumn<int>("target");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("needle");
        using T = TamperingSource::Target;
        for (const BuildUnderTest &build : buildsUnderTest()) {
            if (build.name == QLatin1String("synthetic update"))
                continue;
            const auto row = [&](const char *name, T target, int kind, const char *needle) {
                QTest::newRow(qPrintable(build.name + QStringLiteral(", ") + QLatin1String(name)))
                    << build.directory << int(target) << kind << QString::fromLatin1(needle);
            };
            row("versions", T::Versions, 0, "versions: ");
            row("cdns", T::Cdns, 0, "cdns: ");
            row("build config", T::Object, int(TactObject::BuildConfig), "build config: the config's MD5");
            row("CDN config", T::Object, int(TactObject::CdnConfig), "CDN config: the config's MD5");
            row("encoding table", T::Object, int(TactObject::EncodingTable), "encoding table: BLTE");
            row("install manifest", T::Object, int(TactObject::InstallManifest), "install manifest: BLTE");
        }
    }

    void tamperedInputs()
    {
        QFETCH(QString, directory);
        QFETCH(int, target);
        QFETCH(int, kind);
        QFETCH(QString, needle);
        TamperingSource source{directory, static_cast<TamperingSource::Target>(target), static_cast<TactObject>(kind)};
        const auto plan = planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
        QVERIFY(!plan.ok());
        QVERIFY2(plan.error().message.contains(needle), qPrintable(plan.error().message));
    }

    void requestRefusals()
    {
        RecordedSource source(standardRecording());
        VERIFY_ERROR(planInstall(source, PlanRequest{QStringLiteral("xx"), QStringLiteral("enUS")}), ErrorKind::NotFound, "versions");
        VERIFY_ERROR(planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("xxYY")}), ErrorKind::NotFound,
                     "there is no tag 'xxYY'");
        RecordedSource empty(QStringLiteral("/nonexistent/tavern"));
        VERIFY_ERROR(planInstall(empty, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")}), ErrorKind::NotFound, "is not in");
    }

    // Acceptance criteria 1 and 3: the command prints the version and the
    // files with their sizes, as JSON, from the recording alone; on the
    // synthetic build, the declared targets with the sizes of their files.
    void commandJson()
    {
        const Declared want = declared();
        const auto &builds = standardBuilds();
        const Run result = run(planArguments(standardRecording()) << QStringLiteral("--json"));
        QCOMPARE(result.status, 0);
        QVERIFY(result.err.isEmpty());
        const QJsonObject object = QJsonDocument::fromJson(result.out.toUtf8()).object();
        QCOMPARE(object.value(QLatin1String("version")).toString(), builds.game.versionsName);
        QCOMPARE(object.value(QLatin1String("buildId")).toInteger(), qint64(builds.game.buildId));
        QCOMPARE(object.value(QLatin1String("region")).toString(), QStringLiteral("eu"));
        QCOMPARE(object.value(QLatin1String("locale")).toString(), QStringLiteral("enUS"));
        const QJsonObject totals = object.value(QLatin1String("totals")).toObject();
        QCOMPARE(totals.value(QLatin1String("files")).toInteger(), qint64(want.kept));
        QCOMPARE(totals.value(QLatin1String("bytes")).toInteger(), qint64(want.keptBytes));
        QCOMPARE(totals.value(QLatin1String("droppedEntries")).toInteger(), qint64(want.dropped));
        const QJsonArray files = object.value(QLatin1String("files")).toArray();
        QCOMPARE(qsizetype(files.size()), want.kept);
        QHash<QByteArray, qsizetype> sizes;
        for (const tavern::test::SyntheticFile &file : builds.game.files)
            sizes.insert(file.path, file.content.size());
        for (const QJsonValue &value : files) {
            const QJsonObject file = value.toObject();
            const QString path = file.value(QLatin1String("path")).toString();
            QVERIFY2(want.sourceOf.contains(path), qPrintable(path));
            QCOMPARE(file.value(QLatin1String("size")).toInteger(), qint64(sizes.value(want.sourceOf.value(path))));
            QVERIFY(md5FromHex(file.value(QLatin1String("contentKey")).toString()).has_value());
            QVERIFY(md5FromHex(file.value(QLatin1String("encodingKey")).toString()).has_value());
        }
        QCOMPARE(qsizetype(object.value(QLatin1String("dropped")).toArray().size()), want.dropped);
    }

    void commandText()
    {
        const Declared want = declared();
        const auto &builds = standardBuilds();
        const Run result = run(planArguments(standardRecording()));
        QCOMPARE(result.status, 0);
        const QStringList lines = result.out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QVERIFY(lines.first().startsWith(
            QStringLiteral("Hearthstone %1 (build %2), region eu, locale enUS").arg(builds.game.versionsName).arg(builds.game.buildId)));
        QCOMPARE(lines.size(), 5 + want.kept);
        QVERIFY2(lines.at(3).startsWith(QStringLiteral("install: %1 files, %2 bytes").arg(want.kept).arg(want.keptBytes)), qPrintable(lines.at(3)));
        // The first file in path order, with its size and content key.
        const QByteArray source = want.sourceOf.value(want.targets.first());
        for (const tavern::test::SyntheticFile &file : builds.game.files)
            if (file.path == source)
                QCOMPARE(lines.at(5), QStringLiteral("%1\t%2\t%3").arg(file.content.size()).arg(toHex(md5Of(file.content)), want.targets.first()));
    }

    // The recorded build's numbers, through the command.
    void recordedCommandJson()
    {
        TAVERN_REQUIRE_REFERENCE_MANIFEST();
        const Run result = run(planArguments(recordedDirectory()) << QStringLiteral("--json"));        QCOMPARE(result.status, 0);
        QVERIFY(result.err.isEmpty());
        const QJsonObject object = QJsonDocument::fromJson(result.out.toUtf8()).object();
        QCOMPARE(object.value(QLatin1String("version")).toString(), QStringLiteral("37.0.2.256589.255790"));
        QCOMPARE(object.value(QLatin1String("buildId")).toInteger(), 256589);
        QCOMPARE(object.value(QLatin1String("region")).toString(), QStringLiteral("eu"));
        QCOMPARE(object.value(QLatin1String("locale")).toString(), QStringLiteral("enUS"));
        const QJsonObject totals = object.value(QLatin1String("totals")).toObject();
        QCOMPARE(totals.value(QLatin1String("files")).toInteger(), 5390);
        QCOMPARE(totals.value(QLatin1String("bytes")).toInteger(), Q_INT64_C(13197253491));
        QCOMPARE(totals.value(QLatin1String("droppedEntries")).toInteger(), 134);
        const QJsonArray files = object.value(QLatin1String("files")).toArray();
        QCOMPARE(files.size(), 5390);
        const QHash<QString, ReferenceFile> reference = referenceManifest();
        for (const QJsonValue &value : files) {
            const QJsonObject file = value.toObject();
            const QString path = file.value(QLatin1String("path")).toString();
            QVERIFY2(reference.contains(path), qPrintable(path));
            QCOMPARE(quint64(file.value(QLatin1String("size")).toInteger()), reference.value(path).size);
            QVERIFY(md5FromHex(file.value(QLatin1String("contentKey")).toString()).has_value());
            QVERIFY(md5FromHex(file.value(QLatin1String("encodingKey")).toString()).has_value());
        }
        QCOMPARE(object.value(QLatin1String("dropped")).toArray().size(), 134);
    }

    void recordedCommandText()
    {
        TAVERN_REQUIRE_RECORDING();
        const Run result = run(planArguments(recordedDirectory()));
        QCOMPARE(result.status, 0);
        const QStringList lines = result.out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QVERIFY(lines.first().startsWith(QStringLiteral("Hearthstone 37.0.2.256589.255790 (build 256589), region eu, locale enUS")));
        QCOMPARE(lines.size(), 5 + 5390);
        QVERIFY(lines.at(3).startsWith(QStringLiteral("install: 5390 files, 13197253491 bytes")));
        QCOMPARE(lines.at(5), QStringLiteral("27136\td63b546c19e490d33b272e1f46632d2a\tBin/Hearthstone_Data/Managed/AppsFlyer.dll"));
    }

    void commandRefusals_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QString>("message");
        const QString dir = standardRecording();
        QTest::newRow("no fixtures") << QStringList{QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"),
                                                    QStringLiteral("--locale"), QStringLiteral("enUS")}
                                     << QStringLiteral("cannot download yet");
        QTest::newRow("no region") << QStringList{QStringLiteral("plan"), QStringLiteral("--locale"), QStringLiteral("enUS"),
                                                  QStringLiteral("--fixtures"), dir}
                                   << QStringLiteral("'plan' needs --region");
        QTest::newRow("no locale") << QStringList{QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"),
                                                  QStringLiteral("--fixtures"), dir}
                                   << QStringLiteral("'plan' needs --locale");
        QTest::newRow("unknown option") << QStringList{QStringLiteral("plan"), QStringLiteral("--colour"), QStringLiteral("red")}
                                        << QStringLiteral("'plan' does not take '--colour'");
        QTest::newRow("twice") << QStringList{QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"),
                                              QStringLiteral("--region"), QStringLiteral("us")}
                               << QStringLiteral("'--region' is given twice");
        QTest::newRow("no value") << QStringList{QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("--locale"),
                                                 QStringLiteral("enUS")}
                                  << QStringLiteral("'--region' needs a value");
        QTest::newRow("unknown locale") << QStringList{QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"),
                                                       QStringLiteral("--locale"), QStringLiteral("xxYY"),
                                                       QStringLiteral("--fixtures"), dir}
                                        << QStringLiteral("there is no tag 'xxYY'");
        QTest::newRow("missing directory") << QStringList{QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"),
                                                          QStringLiteral("--locale"), QStringLiteral("enUS"),
                                                          QStringLiteral("--fixtures"), QStringLiteral("/nonexistent/tavern")}
                                           << QStringLiteral("versions is not in /nonexistent/tavern");
    }

    void commandRefusals()
    {
        QFETCH(QStringList, arguments);
        QFETCH(QString, message);
        const Run result = run(arguments);
        QCOMPARE(result.status, 1);
        QVERIFY(result.out.isEmpty());
        QVERIFY2(result.err.contains(message), qPrintable(result.err));
        const Run json = run(arguments << QStringLiteral("--json"));
        QCOMPARE(json.status, 1);
        QVERIFY2(QJsonDocument::fromJson(json.err.toUtf8()).object().value(QLatin1String("error")).toString().contains(message),
                 qPrintable(json.err));
    }
};

QTEST_GUILESS_MAIN(TestPlan)
#include "tst_plan.moc"
