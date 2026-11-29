// The install plan and `tavern plan`, checked offline on the recorded build
// against the reference install: the files the plan puts in the game
// directory must be exactly the Blizzard part of
// fixtures/reference-manifest.tsv (behaviour card doc-4, groups A and B:
// 5 390 paths, 5 387 with Blizzard's bytes and three DLLs changed by the
// earlier launcher), and the rest of the reference install exactly the 17
// files doc-4 lists as added. The numbers are those of
// tools/compare_install.py ("manifest selected=5524 unique_keys=5497
// mapped=5390 dropped=134"). Also the mapping rules one by one, and every
// step of the plan refusing a tampered input.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QtTest>

#include "commandline.h"
#include "fixtures.h"
#include "installlayout.h"
#include "installplan.h"
#include "md5.h"
#include "tactsource.h"

using namespace tavern;
using tavern::test::fixturePath;
using tavern::test::recordedBuild;

namespace {

#define VERIFY_OK(result) QVERIFY2((result).ok(), (result).ok() ? "" : qPrintable((result).error().message))

#define VERIFY_ERROR(result, errorKind, needle)                                                                   \
    do {                                                                                                         \
        const auto &verifyResult = (result);                                                                     \
        QVERIFY2(!verifyResult.ok(), "expected an error");                                                       \
        QVERIFY2(verifyResult.error().kind == (errorKind), qPrintable(verifyResult.error().message));            \
        QVERIFY2(verifyResult.error().message.contains(QLatin1String(needle)), qPrintable(verifyResult.error().message)); \
    } while (false)

QString recordedDirectory()
{
    return fixturePath(QLatin1String(recordedBuild));
}

struct ReferenceFile {
    QString md5;
    quint64 size = 0;
};

// fixtures/reference-manifest.tsv: "<md5>\t<size>\t<path>" per file.
QHash<QString, ReferenceFile> referenceManifest()
{
    QFile file(fixturePath(QStringLiteral("reference-manifest.tsv")));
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

// The three DLLs of doc-4's "Zmiana w trzech DLL": Blizzard's MD5 (the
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

// doc-4's 17 added files: the Unity player, the stand-ins, the icon, the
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

    TamperingSource(Target target, TactObject kind = TactObject::BuildConfig)
        : m_inner(recordedDirectory()), m_target(target), m_kind(kind)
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

QStringList planArguments()
{
    return {QStringLiteral("plan"), QStringLiteral("--region"), QStringLiteral("eu"), QStringLiteral("--locale"),
            QStringLiteral("enUS"), QStringLiteral("--fixtures"), recordedDirectory()};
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

    void recordedPlan()
    {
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
        // doc-4's table: 210, 1, 5 179 kept; 81 and 53 left out.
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
        // doc-4's groups A and B.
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
        QTest::addColumn<int>("target");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("needle");
        using T = TamperingSource::Target;
        QTest::newRow("versions") << int(T::Versions) << 0 << QStringLiteral("versions: ");
        QTest::newRow("cdns") << int(T::Cdns) << 0 << QStringLiteral("cdns: ");
        QTest::newRow("build config") << int(T::Object) << int(TactObject::BuildConfig) << QStringLiteral("build config: the config's MD5");
        QTest::newRow("CDN config") << int(T::Object) << int(TactObject::CdnConfig) << QStringLiteral("CDN config: the config's MD5");
        QTest::newRow("encoding table") << int(T::Object) << int(TactObject::EncodingTable) << QStringLiteral("encoding table: BLTE");
        QTest::newRow("install manifest") << int(T::Object) << int(TactObject::InstallManifest) << QStringLiteral("install manifest: BLTE");
    }

    void tamperedInputs()
    {
        QFETCH(int, target);
        QFETCH(int, kind);
        QFETCH(QString, needle);
        TamperingSource source{static_cast<TamperingSource::Target>(target), static_cast<TactObject>(kind)};
        const auto plan = planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
        QVERIFY(!plan.ok());
        QVERIFY2(plan.error().message.contains(needle), qPrintable(plan.error().message));
    }

    void requestRefusals()
    {
        RecordedSource source(recordedDirectory());
        VERIFY_ERROR(planInstall(source, PlanRequest{QStringLiteral("xx"), QStringLiteral("enUS")}), ErrorKind::NotFound, "versions");
        VERIFY_ERROR(planInstall(source, PlanRequest{QStringLiteral("eu"), QStringLiteral("xxYY")}), ErrorKind::NotFound,
                     "there is no tag 'xxYY'");
        RecordedSource empty(QStringLiteral("/nonexistent/tavern"));
        VERIFY_ERROR(planInstall(empty, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")}), ErrorKind::NotFound, "is not in");
    }

    // Acceptance criteria 1 and 3: the command prints the version and the
    // files with their sizes, as JSON, from the recording alone.
    void commandJson()
    {
        const Run result = run(planArguments() << QStringLiteral("--json"));
        QCOMPARE(result.status, 0);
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

    void commandText()
    {
        const Run result = run(planArguments());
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
        const QString dir = recordedDirectory();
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
