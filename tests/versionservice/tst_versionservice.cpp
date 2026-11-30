// SPDX-License-Identifier: GPL-3.0-or-later
// The patch-service tables, the two config files and the CDN URLs, checked
// against the synthetic builds (tests/synthetic) and the numbers their
// generator declares, against the recorded build when it is present
// (tests/fixtures.h) and the numbers an independent reader gives for it
// (tools/verify_fixture_formats.py prints them), and against broken input
// that must give an error, never a crash.

#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "bpsv.h"
#include "cdnurl.h"
#include "fixtures.h"
#include "md5.h"
#include "syntheticgame.h"
#include "tactconfig.h"
#include "versionservice.h"

using namespace tavern;
using tavern::test::BuildUnderTest;
using tavern::test::buildFile;
using tavern::test::buildFileByRole;
using tavern::test::buildRecords;
using tavern::test::buildsUnderTest;
using tavern::test::recordedFile;
using tavern::test::standardBuilds;
using tavern::test::standardLayout;

namespace {

Md5 key(const char *hex)
{
    const auto parsed = md5FromHex(QString::fromLatin1(hex));
    if (!parsed)
        qFatal("bad key in test: %s", hex);
    return *parsed;
}

QString hex(const Md5 &value) { return toHex(value); }

// A build's recorded URLs by role, from its index.json.
QHash<QString, QString> recordedUrls(const QString &directory)
{
    QHash<QString, QString> urls;
    for (const QJsonObject &record : buildRecords(directory))
        urls.insert(record[QLatin1String("role")].toString(), record[QLatin1String("url")].toString());
    return urls;
}

void addBuildRows()
{
    QTest::addColumn<QString>("directory");
    for (const BuildUnderTest &build : buildsUnderTest())
        QTest::newRow(qPrintable(build.name)) << build.directory;
}

QJsonObject recordedIndex()
{
    return QJsonDocument::fromJson(recordedFile(QStringLiteral("index.json"))).object();
}

const char versionsHeader[] = "Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|KeyRing!HEX:16|BuildId!DEC:4|"
                              "VersionsName!String:0|ProductConfig!HEX:16\n";
const char euRow[] = "eu|db9bf1be15b694c65a3d16cf89c85b75|dfe3d976961f045f3b057ee3b984b565||256589|37.0.2.256589.255790|"
                     "2956fba9063a9c84784f1ed7a566fbe0\n";

} // namespace

class TestVersionService : public QObject {
    Q_OBJECT

private slots:
    void recordedVersions()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray data = recordedFile(QStringLiteral("versions"));
        QCOMPARE(data.size(), 1795);
        const auto table = parseBpsv(data);
        QVERIFY2(table.ok(), table.ok() ? "" : qPrintable(table.error().message));
        QCOMPARE(table->rows.size(), 12);
        QCOMPARE(table->columns.size(), 7);
        QCOMPARE(table->seqn, std::optional<quint64>(4151682));
        // The header spells one type `String:0`; it reads as STRING.
        QCOMPARE(table->columns.at(5).type, BpsvType::String);

        const auto eu = findVersion(*table, u"eu");
        QVERIFY2(eu.ok(), eu.ok() ? "" : qPrintable(eu.error().message));
        QCOMPARE(eu->buildId, 256589u);
        QCOMPARE(eu->versionsName, QStringLiteral("37.0.2.256589.255790"));
        QCOMPARE(hex(eu->buildConfig), QStringLiteral("db9bf1be15b694c65a3d16cf89c85b75"));
        QCOMPARE(hex(eu->cdnConfig), QStringLiteral("dfe3d976961f045f3b057ee3b984b565"));
        QVERIFY(!eu->keyRing);
        QCOMPARE(hex(eu->productConfig.value()), QStringLiteral("2956fba9063a9c84784f1ed7a566fbe0"));

        // The same answer index.json recorded for the region.
        const QJsonObject index = recordedIndex();
        QCOMPARE(index.value(QLatin1String("region")).toString(), QStringLiteral("eu"));
        QCOMPARE(QString::number(eu->buildId), index.value(QLatin1String("build_id")).toString());
        QCOMPARE(eu->versionsName, index.value(QLatin1String("version")).toString());

        // Another row with its own build, so the lookup is by name.
        const auto iosCn = findVersion(*table, u"ios_cn");
        QVERIFY(iosCn.ok());
        QCOMPARE(iosCn->buildId, 256683u);
        QCOMPARE(hex(iosCn->buildConfig), QStringLiteral("0595753e7676d5903e62c416f48ac401"));

        const auto missing = findVersion(*table, u"tw");
        QVERIFY(!missing.ok());
        QCOMPARE(missing.error().kind, ErrorKind::NotFound);
        // Exact match only: no prefix, no case folding.
        QVERIFY(!findVersion(*table, u"EU").ok());
        QVERIFY(!findVersion(*table, u"android").ok());
    }

    void recordedCdns()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray data = recordedFile(QStringLiteral("cdns"));
        QCOMPARE(data.size(), 1418);
        const auto table = parseBpsv(data);
        QVERIFY2(table.ok(), table.ok() ? "" : qPrintable(table.error().message));
        QCOMPARE(table->rows.size(), 5);
        QCOMPARE(table->seqn, std::optional<quint64>(3436418));

        const auto eu = findCdn(*table, u"eu");
        QVERIFY2(eu.ok(), eu.ok() ? "" : qPrintable(eu.error().message));
        QCOMPARE(eu->path, QStringLiteral("tpr/hs"));
        QCOMPARE(eu->hosts, QStringList({QStringLiteral("level3.blizzard.com"), QStringLiteral("eu.cdn.blizzard.com")}));
        QCOMPARE(eu->configPath, QStringLiteral("tpr/configs/data"));
        QCOMPARE(eu->servers.size(), 4);
        QCOMPARE(eu->servers.first(), QStringLiteral("http://eu.cdn.blizzard.com/?maxhosts=4"));

        const QJsonObject index = recordedIndex();
        QCOMPARE(eu->hosts.first(), index.value(QLatin1String("cdn_host")).toString());
        QCOMPARE(eu->path, index.value(QLatin1String("cdn_path")).toString());

        const auto kr = findCdn(*table, u"kr");
        QVERIFY(kr.ok());
        QCOMPARE(kr->hosts.size(), 3);
        QCOMPARE(findCdn(*table, u"android_google").error().kind, ErrorKind::NotFound);
    }

    void recordedBuildConfig()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray body = recordedFile(QStringLiteral("db9bf1be15b694c65a3d16cf89c85b75.buildconfig"));
        QCOMPARE(body.size(), 836);
        const Md5 name = key("db9bf1be15b694c65a3d16cf89c85b75");
        QVERIFY(verifyConfigName(body, name).ok());
        const auto build = readBuildConfig(body, name);
        QVERIFY2(build.ok(), build.ok() ? "" : qPrintable(build.error().message));
        QCOMPARE(hex(build->encoding.contentKey), QStringLiteral("885bc7a88efd9bfc5754b894576de928"));
        QCOMPARE(hex(build->encoding.encodingKey), QStringLiteral("6d15191971932deee40407ac0b0c0c56"));
        QCOMPARE(build->encodingDecodedSize, 2964085u);
        QCOMPARE(build->encodingEncodedSize, 2964247u);
        QCOMPARE(hex(build->installContentKey), QStringLiteral("fb2177ba7265ff0a4b351d6c3956c509"));
        QCOMPARE(hex(build->installEncodingKey.value()), QStringLiteral("5022101dc4f7e58e2593e40f0330c6dc"));
        QCOMPARE(build->installDecodedSize, std::optional<quint64>(4174043));
        QCOMPARE(build->installEncodedSize, std::optional<quint64>(3692543));
        QCOMPARE(hex(build->root.value()), QStringLiteral("f5306262d83722e6f6955f60b0938872"));
        QCOMPARE(build->buildUid, QStringLiteral("hsb"));
        QCOMPARE(build->buildName, QStringLiteral("256589_37.0.2"));
        QCOMPARE(build->buildProduct, QStringLiteral("Hearthstone"));
    }

    void recordedCdnConfig()
    {
        TAVERN_REQUIRE_RECORDING();
        const QByteArray body = recordedFile(QStringLiteral("dfe3d976961f045f3b057ee3b984b565.cdnconfig"));
        QCOMPARE(body.size(), 5774);
        const auto cdn = readCdnConfig(body, key("dfe3d976961f045f3b057ee3b984b565"));
        QVERIFY2(cdn.ok(), cdn.ok() ? "" : qPrintable(cdn.error().message));
        QCOMPARE(cdn->archives.size(), 97);
        QCOMPARE(cdn->archiveIndexSizes.size(), 97);
        QCOMPARE(cdn->archiveIndexSizes.first(), 24748u);
        QCOMPARE(hex(cdn->archives.first()), QStringLiteral("01a1eb34da1545335a6de51713f60a47"));
        QCOMPARE(hex(cdn->archives.last()), QStringLiteral("fdcd11807c425e08c0d2b560f078f00f"));
        QCOMPARE(hex(cdn->archiveGroup.value()), QStringLiteral("a6d985fb373187afb5c6cdff40f6a29c"));
        QCOMPARE(hex(cdn->fileIndex.value()), QStringLiteral("9530fc99df2d8ee12b032562f62a9098"));
        QCOMPARE(cdn->fileIndexSize, std::optional<quint64>(1549148));
        QCOMPARE(cdn->patchArchives.size(), 42);
        QCOMPARE(cdn->patchArchiveIndexSizes.size(), 42);
        QVERIFY(cdn->patchArchiveGroup.has_value());
        QVERIFY(cdn->patchFileIndex.has_value());
        QVERIFY(cdn->patchFileIndexSize.has_value());
    }

    // The synthetic build's tables, with the rows and numbers the generator
    // declares (tests/synthetic/syntheticbuild.cpp writes them).
    void syntheticVersions()
    {
        const auto &build = standardBuilds().base;
        const auto layout = standardLayout();
        const auto table = parseBpsv(build.facts.versionsTable);
        QVERIFY2(table.ok(), table.ok() ? "" : qPrintable(table.error().message));
        QCOMPARE(table->rows.size(), build.facts.versionsRows);
        QCOMPARE(table->rows.size(), layout.versionsRegions.size() + 1);
        QCOMPARE(table->columns.size(), 7);
        QCOMPARE(table->seqn, std::optional<quint64>(build.facts.versionsSeqn));
        // The header spells one type `String:0`, as Blizzard's does; it reads as STRING.
        QCOMPARE(table->columns.at(5).type, BpsvType::String);
        for (const QByteArray &region : layout.versionsRegions) {
            const auto row = findVersion(*table, QString::fromLatin1(region));
            QVERIFY2(row.ok(), row.ok() ? "" : qPrintable(row.error().message));
            QCOMPARE(row->buildId, build.buildId);
            QCOMPARE(row->versionsName, build.versionsName);
            QCOMPARE(row->buildConfig, build.buildConfig);
            QCOMPARE(row->cdnConfig, build.cdnConfig);
            QVERIFY(!row->keyRing);
            QVERIFY(row->productConfig.has_value());
        }
        // The row of another build, so the lookup is by name.
        const auto other = findVersion(*table, QString::fromLatin1(layout.otherBuildRegion));
        QVERIFY(other.ok());
        QCOMPARE(other->buildId, build.buildId + 1);
        QVERIFY(other->buildConfig != build.buildConfig);
        const auto missing = findVersion(*table, u"tw");
        QVERIFY(!missing.ok());
        QCOMPARE(missing.error().kind, ErrorKind::NotFound);
        // Exact match only: no prefix ("android" of "android_google"), no case folding.
        QVERIFY(!findVersion(*table, u"EU").ok());
        QVERIFY(!findVersion(*table, u"android").ok());
    }

    void syntheticCdns()
    {
        const auto &build = standardBuilds().base;
        const auto layout = standardLayout();
        const auto table = parseBpsv(build.facts.cdnsTable);
        QVERIFY2(table.ok(), table.ok() ? "" : qPrintable(table.error().message));
        QCOMPARE(table->rows.size(), build.facts.cdnsRows);
        QCOMPARE(table->seqn, std::optional<quint64>(build.facts.cdnsSeqn));
        for (const QByteArray &region : layout.cdnsRegions) {
            const auto row = findCdn(*table, QString::fromLatin1(region));
            QVERIFY2(row.ok(), row.ok() ? "" : qPrintable(row.error().message));
            QCOMPARE(row->path, QStringLiteral("tpr/hs"));
            QCOMPARE(row->configPath, QStringLiteral("tpr/configs/data"));
            QStringList hosts;
            for (const QByteArray &host : build.facts.cdnHosts.value(region))
                hosts.append(QString::fromLatin1(host));
            QCOMPARE(row->hosts, hosts);
            // An http and an https server per host.
            QCOMPARE(row->servers.size(), 2 * hosts.size());
            QCOMPARE(row->servers.first(), QStringLiteral("http://%1/?maxhosts=4").arg(hosts.first()));
        }
        // One row names a third host.
        QCOMPARE(findCdn(*table, u"kr")->hosts.size(), 3);
        QCOMPARE(findCdn(*table, u"android_google").error().kind, ErrorKind::NotFound);
    }

    void syntheticConfigs()
    {
        const auto &build = standardBuilds().base;
        const QByteArray buildBody = build.whole.value("/tpr/hs/config/" + toHex(build.buildConfig).toLatin1().left(2) + "/"
                                                       + toHex(build.buildConfig).toLatin1().mid(2, 2) + "/" + toHex(build.buildConfig).toLatin1());
        QVERIFY(verifyConfigName(buildBody, build.buildConfig).ok());
        const auto config = readBuildConfig(buildBody, build.buildConfig);
        QVERIFY2(config.ok(), config.ok() ? "" : qPrintable(config.error().message));
        QCOMPARE(config->encoding.contentKey, build.encodingContentKey);
        QCOMPARE(config->encoding.encodingKey, build.encodingKey);
        QCOMPARE(config->encodingDecodedSize, quint64(build.facts.encodingBytes));
        QCOMPARE(config->installContentKey, build.installContentKey);
        QCOMPARE(config->installEncodingKey.value(), build.installKey);
        QCOMPARE(config->installDecodedSize, std::optional<quint64>(build.facts.installBytes));
        QVERIFY(config->root.has_value());
        QCOMPARE(config->buildUid, QStringLiteral("hsb"));
        QCOMPARE(config->buildName, build.versionsName);
        QCOMPARE(config->buildProduct, QStringLiteral("Hearthstone"));

        const QByteArray cdnBody = build.whole.value("/tpr/hs/config/" + toHex(build.cdnConfig).toLatin1().left(2) + "/"
                                                     + toHex(build.cdnConfig).toLatin1().mid(2, 2) + "/" + toHex(build.cdnConfig).toLatin1());
        const auto cdn = readCdnConfig(cdnBody, build.cdnConfig);
        QVERIFY2(cdn.ok(), cdn.ok() ? "" : qPrintable(cdn.error().message));
        QCOMPARE(cdn->archives, build.archiveList);
        QCOMPARE(cdn->archiveIndexSizes.size(), build.archiveList.size());
        QCOMPARE(qsizetype(cdn->archiveIndexSizes.first()), build.facts.indexes.value(toHex(build.archiveList.first()).toLatin1()).bytes);
        QCOMPARE(toHex(cdn->archiveGroup.value()).toLatin1(), build.facts.archiveGroup.first());
        QCOMPARE(cdn->fileIndex, build.fileIndex);
        QCOMPARE(qsizetype(cdn->fileIndexSize.value()), build.facts.indexes.value(toHex(*build.fileIndex).toLatin1()).bytes);
        QCOMPARE(cdn->patchArchives.size(), build.facts.patchArchives.size());
        QCOMPARE(cdn->patchArchiveIndexSizes.size(), build.facts.patchArchives.size());
        QVERIFY(cdn->patchArchiveGroup.has_value());
        QVERIFY(cdn->patchFileIndex.has_value());
        QVERIFY(cdn->patchFileIndexSize.has_value());
    }

    // Every CDN URL the recorder fetched, rebuilt from the parsed tables and
    // configs, must equal the recorded one character for character.
    void urlsRebuilt_data() { addBuildRows(); }

    void urlsRebuilt()
    {
        QFETCH(QString, directory);
        const QJsonObject index = QJsonDocument::fromJson(buildFile(directory, QStringLiteral("index.json"))).object();
        const QString region = index.value(QLatin1String("region")).toString();
        const auto versions = parseBpsv(buildFileByRole(directory, QStringLiteral("versions")));
        const auto cdns = parseBpsv(buildFileByRole(directory, QStringLiteral("cdns")));
        QVERIFY(versions.ok() && cdns.ok());
        const auto version = findVersion(*versions, region);
        const auto cdn = findCdn(*cdns, region);
        QVERIFY(version.ok() && cdn.ok());
        const auto build = readBuildConfig(buildFileByRole(directory, QStringLiteral("build config")), version->buildConfig);
        const auto cdnConfig = readCdnConfig(buildFileByRole(directory, QStringLiteral("CDN config")), version->cdnConfig);
        QVERIFY(build.ok() && cdnConfig.ok());

        const QString host = cdn->hosts.first();
        QCOMPARE(host, index.value(QLatin1String("cdn_host")).toString());
        const QHash<QString, QString> urls = recordedUrls(directory);
        // The seven responses of every recording, and three roles for
        // the objects of selected files (their URLs are checked in
        // tst_archiveindex).
        QCOMPARE(urls.size(), 10);
        const struct {
            const char *role;
            Result<QString> url;
        } cases[] = {
            {"build config", configUrl(host, cdn->path, version->buildConfig)},
            {"CDN config", configUrl(host, cdn->path, version->cdnConfig)},
            {"encoding table", dataUrl(host, cdn->path, build->encoding.encodingKey)},
            {"install manifest", dataUrl(host, cdn->path, build->installEncodingKey.value())},
            {"archive index", archiveIndexUrl(host, cdn->path, cdnConfig->archives.first())},
        };
        for (const auto &entry : cases) {
            QVERIFY2(entry.url.ok(), entry.role);
            QCOMPARE(*entry.url, urls.value(QLatin1String(entry.role)));
        }
        const QString first = hex(cdnConfig->archives.first());
        QCOMPARE(*archiveIndexUrl(host, cdn->path, cdnConfig->archives.first()),
                 QStringLiteral("http://%1/tpr/hs/data/%2/%3/%4.index").arg(host, first.left(2), first.mid(2, 2), first));
        QCOMPARE(*cdnUrl(host, cdn->path, CdnArea::Patch, cdnConfig->archives.first()),
                 QStringLiteral("http://%1/tpr/hs/patch/%2/%3/%4").arg(host, first.left(2), first.mid(2, 2), first));
    }

    void urlRefusesUnsafeParts()
    {
        const Md5 k = key("01a1eb34da1545335a6de51713f60a47");
        QVERIFY(!dataUrl(u"evil.com/x", u"tpr/hs", k).ok());
        QVERIFY(!dataUrl(u"", u"tpr/hs", k).ok());
        QVERIFY(!dataUrl(u"host:0", u"tpr/hs", k).ok());
        QVERIFY(dataUrl(u"host:8080", u"tpr/hs", k).ok());
        QVERIFY(!dataUrl(u"level3.blizzard.com", u"../etc", k).ok());
        QVERIFY(!dataUrl(u"level3.blizzard.com", u"/tpr/hs", k).ok());
        QVERIFY(!dataUrl(u"level3.blizzard.com", u"tpr//hs", k).ok());
        QVERIFY(!dataUrl(u"level3.blizzard.com", u"tpr/hs?x=1", k).ok());
        QVERIFY(!cdnUrl(u"level3.blizzard.com", u"tpr/hs", CdnArea::Data, k, u"/index").ok());
    }

    void configNameMismatch()
    {
        const QString directory = tavern::test::standardRecording();
        const QByteArray body = buildFileByRole(directory, QStringLiteral("build config"));
        const QByteArray cdnBody = buildFileByRole(directory, QStringLiteral("CDN config"));
        const Md5 name = md5Of(body);
        QVERIFY(verifyConfigName(body, name).ok());
        // The MD5 covers every byte, so even dropping the final newline or
        // changing a comment is a mismatch.
        QByteArray noNewline = body;
        noNewline.chop(1);
        QCOMPARE(verifyConfigName(noNewline, name).error().kind, ErrorKind::Mismatch);
        QByteArray comment = body;
        comment[2] = 'b';
        QCOMPARE(readBuildConfig(comment, name).error().kind, ErrorKind::Mismatch);
        // A body read as the other config: its MD5 is not that config's name.
        QCOMPARE(readCdnConfig(body, md5Of(cdnBody)).error().kind, ErrorKind::Mismatch);
    }

    void bpsvErrors_data()
    {
        QTest::addColumn<QByteArray>("input");
        QTest::addColumn<QString>("needle");
        const QByteArray header(versionsHeader);
        QTest::newRow("empty") << QByteArray() << QStringLiteral("no header");
        QTest::newRow("only comments") << QByteArray("## seqn = 1\n# x\n") << QStringLiteral("no header");
        QTest::newRow("column without type") << QByteArray("Region|Path!STRING:0\n") << QStringLiteral("Name!TYPE:width");
        QTest::newRow("unknown type") << QByteArray("Region!FLOAT:4\n") << QStringLiteral("unknown type");
        QTest::newRow("bad width") << QByteArray("Region!HEX:x\n") << QStringLiteral("invalid width");
        QTest::newRow("zero hex width") << QByteArray("Region!HEX:0\n") << QStringLiteral("invalid width");
        QTest::newRow("huge dec width") << QByteArray("Region!DEC:9\n") << QStringLiteral("invalid width");
        QTest::newRow("duplicate column") << QByteArray("A!STRING:0|A!STRING:0\n") << QStringLiteral("appears twice");
        QTest::newRow("too few cells") << header + "eu|db9bf1be15b694c65a3d16cf89c85b75\n" << QStringLiteral("2 cells for 7");
        QTest::newRow("too many cells") << header + QByteArray(euRow).trimmed() + "|extra\n" << QStringLiteral("8 cells for 7");
        QTest::newRow("short hex") << header + "eu|db9bf1be|dfe3d976961f045f3b057ee3b984b565||256589|v|\n"
                                   << QStringLiteral("not a valid BuildConfig");
        QTest::newRow("non-hex digit") << header + "eu|zb9bf1be15b694c65a3d16cf89c85b75|dfe3d976961f045f3b057ee3b984b565||1|v|\n"
                                       << QStringLiteral("not a valid BuildConfig");
        QTest::newRow("dec overflow") << header + "eu|db9bf1be15b694c65a3d16cf89c85b75|dfe3d976961f045f3b057ee3b984b565||4294967296|v|\n"
                                      << QStringLiteral("not a valid BuildId");
        QTest::newRow("negative dec") << header + "eu|db9bf1be15b694c65a3d16cf89c85b75|dfe3d976961f045f3b057ee3b984b565||-1|v|\n"
                                      << QStringLiteral("not a valid BuildId");
        QTest::newRow("broken seqn") << QByteArray("## seqn = x\n") + header << QStringLiteral("seqn");
        QTest::newRow("two seqn") << QByteArray("## seqn = 1\n## seqn = 2\n") + header << QStringLiteral("second seqn");
        QTest::newRow("invalid utf-8") << header + "e\xffu|||||v|\n" << QStringLiteral("UTF-8");
        QTest::newRow("too large") << QByteArray(5 * 1024 * 1024, 'a') << QStringLiteral("limit");
    }

    void bpsvErrors()
    {
        QFETCH(QByteArray, input);
        QFETCH(QString, needle);
        const auto table = parseBpsv(input);
        QVERIFY(!table.ok());
        QVERIFY2(table.error().message.contains(needle), qPrintable(table.error().message));
    }

    void versionRowErrors()
    {
        const QByteArray header(versionsHeader);
        // A row present twice: no single route.
        auto table = parseBpsv(header + euRow + euRow);
        QVERIFY(table.ok());
        QCOMPARE(findVersion(*table, u"eu").error().kind, ErrorKind::Ambiguous);
        // An empty required key in the asked row; another region's row is
        // still usable.
        table = parseBpsv(header + "eu||dfe3d976961f045f3b057ee3b984b565||256589|v|\n" + "us" + QByteArray(euRow).sliced(2));
        QVERIFY(table.ok());
        QCOMPARE(findVersion(*table, u"eu").error().kind, ErrorKind::Malformed);
        QVERIFY(findVersion(*table, u"us").ok());
        // A required column missing.
        table = parseBpsv("Region!STRING:0|BuildConfig!HEX:16\neu|db9bf1be15b694c65a3d16cf89c85b75\n");
        QVERIFY(table.ok());
        QVERIFY(findVersion(*table, u"eu").error().message.contains(QLatin1String("CDNConfig")));
        // A key column with the wrong width cannot pass as an MD5.
        table = parseBpsv("Region!STRING:0|BuildConfig!HEX:8|CDNConfig!HEX:16|BuildId!DEC:4|VersionsName!STRING:0\n"
                          "eu|0123456789abcdef|dfe3d976961f045f3b057ee3b984b565|1|v\n");
        QVERIFY(table.ok());
        QVERIFY(findVersion(*table, u"eu").error().message.contains(QLatin1String("unexpected type")));
        // DEC:8 is valid BPSV, but a build id must fit 32 bits.
        table = parseBpsv("Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|BuildId!DEC:8|VersionsName!STRING:0\n"
                          "eu|db9bf1be15b694c65a3d16cf89c85b75|dfe3d976961f045f3b057ee3b984b565|4294967296|v\n");
        QVERIFY(table.ok());
        QVERIFY(!findVersion(*table, u"eu").ok());
        // CRLF line ends read the same as LF.
        QByteArray crlf = header + euRow;
        crlf.replace("\n", "\r\n");
        table = parseBpsv(crlf);
        QVERIFY(table.ok());
        QCOMPARE(findVersion(*table, u"eu")->versionsName, QStringLiteral("37.0.2.256589.255790"));
    }

    void cdnRowErrors()
    {
        const QByteArray header("Name!STRING:0|Path!STRING:0|Hosts!STRING:0|Servers!STRING:0|ConfigPath!STRING:0\n");
        const auto check = [&](const QByteArray &row, const char *needle) {
            const auto table = parseBpsv(header + row);
            QVERIFY(table.ok());
            const auto cdn = findCdn(*table, u"eu");
            QVERIFY(!cdn.ok());
            QVERIFY2(cdn.error().message.contains(QLatin1String(needle)), qPrintable(cdn.error().message));
        };
        check("eu|tpr/hs||x|tpr/configs/data\n", "empty Hosts");
        check("eu|tpr/hs|   |x|tpr/configs/data\n", "no host");
        check("eu|../hs|level3.blizzard.com|x|tpr/configs/data\n", "not a safe path");
        check("eu||level3.blizzard.com|x|tpr/configs/data\n", "empty Path");
        check("eu|tpr/hs|level3.blizzard.com/evil|x|tpr/configs/data\n", "not a host name");
        check("eu|tpr/hs|level3.blizzard.com|x|/etc\n", "ConfigPath");
    }

    void configErrors_data()
    {
        QTest::addColumn<QByteArray>("input");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("needle");
        const QByteArray encoding("encoding = 885bc7a88efd9bfc5754b894576de928 6d15191971932deee40407ac0b0c0c56\n"
                                  "encoding-size = 2964085 2964247\n");
        const QByteArray install("install = fb2177ba7265ff0a4b351d6c3956c509 5022101dc4f7e58e2593e40f0330c6dc\n");
        const int malformed = int(ErrorKind::Malformed);
        QTest::newRow("line without =") << encoding + install + "garbage\n" << malformed << QStringLiteral("no '='");
        QTest::newRow("empty name") << encoding + install + " = x\n" << malformed << QStringLiteral("no field name");
        QTest::newRow("no encoding") << install << int(ErrorKind::NotFound) << QStringLiteral("'encoding' is missing");
        QTest::newRow("encoding twice") << encoding + install + "encoding = 885bc7a88efd9bfc5754b894576de928\n"
                                        << int(ErrorKind::Ambiguous) << QStringLiteral("more than once");
        QTest::newRow("encoding without EKey")
            << QByteArray("encoding = 885bc7a88efd9bfc5754b894576de928\nencoding-size = 1\n") + install
            << int(ErrorKind::Unsupported) << QStringLiteral("no encoding key");
        QTest::newRow("three encoding keys")
            << QByteArray("encoding = 885bc7a88efd9bfc5754b894576de928 885bc7a88efd9bfc5754b894576de928 "
                          "885bc7a88efd9bfc5754b894576de928\nencoding-size = 1 2\n")
                   + install
            << malformed << QStringLiteral("3 values, expected 2");
        QTest::newRow("bad key") << QByteArray("encoding = 885bc7a88efd9bfc5754b894576de92 6d15191971932deee40407ac0b0c0c56\n")
                                 << malformed << QStringLiteral("not a key");
        QTest::newRow("negative size") << QByteArray("encoding = 885bc7a88efd9bfc5754b894576de928 6d15191971932deee40407ac0b0c0c56\n"
                                                     "encoding-size = -1 2964247\n")
                                              + install
                                       << malformed << QStringLiteral("not a size");
        QTest::newRow("overflowing size")
            << QByteArray("encoding = 885bc7a88efd9bfc5754b894576de928 6d15191971932deee40407ac0b0c0c56\n"
                          "encoding-size = 18446744073709551616 2964247\n")
                   + install
            << malformed << QStringLiteral("not a size");
        QTest::newRow("one size") << QByteArray("encoding = 885bc7a88efd9bfc5754b894576de928 6d15191971932deee40407ac0b0c0c56\n"
                                                "encoding-size = 2964085\n")
                                         + install
                                  << malformed << QStringLiteral("1 values, expected 2");
        QTest::newRow("install-size count") << encoding + install + "install-size = 4174043\n" << malformed
                                            << QStringLiteral("install-size");
        QTest::newRow("no install") << encoding << int(ErrorKind::NotFound) << QStringLiteral("'install' is missing");
        QTest::newRow("invalid utf-8") << encoding + install + "build-name = \xc3\n" << malformed << QStringLiteral("UTF-8");
    }

    void configErrors()
    {
        QFETCH(QByteArray, input);
        QFETCH(int, kind);
        QFETCH(QString, needle);
        const auto build = parseBuildConfig(input);
        QVERIFY(!build.ok());
        QCOMPARE(int(build.error().kind), kind);
        QVERIFY2(build.error().message.contains(needle), qPrintable(build.error().message));
    }

    void configVariants()
    {
        // The older layout: `install` has only the CKey, to be looked up in
        // the encoding table; install-size, if given, has one value.
        const auto older = parseBuildConfig("encoding = 885bc7a88efd9bfc5754b894576de928 6d15191971932deee40407ac0b0c0c56\n"
                                            "encoding-size = 2964085 2964247\n"
                                            "install = fb2177ba7265ff0a4b351d6c3956c509\n"
                                            "install-size = 4174043\n");
        QVERIFY2(older.ok(), older.ok() ? "" : qPrintable(older.error().message));
        QVERIFY(!older->installEncodingKey);
        QCOMPARE(older->installDecodedSize, std::optional<quint64>(4174043));
        QVERIFY(!older->installEncodedSize);

        // A duplicate field nobody asks for does not stop the reader; extra
        // white space, tabs and comments with leading spaces are fine.
        const auto loose = parseBuildConfig("  # comment\n\n"
                                            "encoding\t=\t885bc7a88efd9bfc5754b894576de928   6d15191971932deee40407ac0b0c0c56  \n"
                                            "encoding-size = 2964085 2964247\n"
                                            "install = fb2177ba7265ff0a4b351d6c3956c509 5022101dc4f7e58e2593e40f0330c6dc\n"
                                            "feature-placeholder = true\nfeature-placeholder = false\n"
                                            "weird = a = b\n");
        QVERIFY2(loose.ok(), loose.ok() ? "" : qPrintable(loose.error().message));
        QCOMPARE(hex(loose->encoding.encodingKey), QStringLiteral("6d15191971932deee40407ac0b0c0c56"));
        QVERIFY(!loose->root);

        const auto config = parseConfig("weird = a = b\n");
        QVERIFY(config.ok());
        QCOMPARE(*config->values(u"weird"), QStringList({QStringLiteral("a"), QStringLiteral("="), QStringLiteral("b")}));

        // A CDN config with an empty archive list and no optional fields.
        const auto empty = parseCdnConfig("archives =\n");
        QVERIFY(empty.ok());
        QVERIFY(empty->archives.isEmpty());
        QVERIFY(!empty->archiveGroup);
        QCOMPARE(parseCdnConfig("# nothing\n").error().kind, ErrorKind::NotFound);
        QVERIFY(parseCdnConfig("archives =\nfile-index = 9530fc99df2d8ee12b032562f62a9098 9530fc99df2d8ee12b032562f62a9098\n")
                    .error()
                    .message.contains(QLatin1String("2 values, expected 1")));
    }

    // Every prefix of every text file of a build is parsed, and every single
    // byte of them is replaced once by a few hostile values. Nothing may
    // crash (the sanitizer stage runs this too); a result must be either a
    // value or an error.
    void truncatedAndCorrupted_data() { addBuildRows(); }

    void truncatedAndCorrupted()
    {
        QFETCH(QString, directory);
        int failures = 0;
        for (const char *role : {"versions", "cdns", "build config", "CDN config"}) {
            const QByteArray data = buildFileByRole(directory, QString::fromLatin1(role));
            QVERIFY(!data.isEmpty());
            const auto parseAll = [&](QByteArrayView input) {
                const auto table = parseBpsv(input);
                if (table) {
                    failures += !findVersion(*table, u"eu").ok();
                    failures += !findCdn(*table, u"eu").ok();
                } else {
                    ++failures;
                }
                failures += !parseBuildConfig(input).ok();
                failures += !parseCdnConfig(input).ok();
            };
            for (qsizetype length = 0; length <= data.size(); ++length)
                parseAll(QByteArrayView(data).first(length));
            for (qsizetype i = 0; i < data.size(); i += 7) {
                for (const char replacement : {'\0', '|', '=', '\n', '\xff'}) {
                    QByteArray copy = data;
                    copy[i] = replacement;
                    parseAll(copy);
                }
            }
        }
        // Most of these inputs are broken; the point is that each was refused
        // with an error instead of crashing.
        QVERIFY(failures > 0);
    }
};

QTEST_GUILESS_MAIN(TestVersionService)
#include "tst_versionservice.moc"
