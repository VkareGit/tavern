// SPDX-License-Identifier: GPL-3.0-or-later
// The installer (src/install), offline: two synthetic
// builds of a tiny fake game (tests/synthetic/syntheticbuild.h) with added,
// changed, removed, shared, dropped and unselected files, served by the
// local test server of tests/net together with a fake Unity release API and
// package (tests/unity/testpackages.h). Every check is made from outside the
// installer: an independent MD5 of each file on disk against the manifest's
// content key, the server's request log for what was fetched, inode
// numbers for what was reused, and the tree itself after an interruption.
//
// The interruptions: every named point of the transaction failing in
// process (as an error would), the tavern command killed with SIGKILL at
// several points (TAVERN_CRASH_AT), and Ctrl+C (SIGINT) during a slow
// download. Each must leave the previous install, or on a first install no
// game directory at all, and the next run must finish without fetching a
// proven object again.

#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest>
#include <QScopeGuard>

#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "dirhandle.h"
#include "ensureplayer.h"
#include "filetree.h"
#include "installer.h"
#include "installstate.h"
#include "objectstore.h"
#include "playerfiles.h"
#include "installlock.h"
#include "monoconfig.h"
#include "preflight.h"
#include "standins.h"
#include "tokenplace.h"
#include "clientconfig.h"
#include "gameprofile.h"
#include "logincallback.h"
#include "tokencipher.h"
#include "syntheticbuild.h"
#include "testpackages.h"
#include "testserver.h"

using namespace tavern;
using namespace tavern::install;
using namespace tavern::test;
using namespace std::chrono_literals;

namespace {

constexpr char unityVersion[] = "6000.3.11f1";

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    // Every other 4 KiB compressible, so the BLTE objects mix N and Z.
    for (qsizetype i = 4096; i < size; i += 8192)
        for (qsizetype n = i; n < std::min(size, i + 4096); ++n)
            data[n] = char('a' + n % 5);
    return data;
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QString md5Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());
}

quint64 inodeOf(const QString &path)
{
    struct stat status{};
    return ::lstat(QFile::encodeName(path).constData(), &status) == 0 ? quint64(status.st_ino) : 0;
}

quint32 modeOf(const QString &path)
{
    struct stat status{};
    return ::lstat(QFile::encodeName(path).constData(), &status) == 0 ? quint32(status.st_mode) & 07777 : 0xffffffffu;
}

QStringList treeOf(const QString &root)
{
    QStringList list;
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext())
        list.append(QDir(root).relativeFilePath(it.next()));
    list.sort();
    return list;
}

net::Settings quick()
{
    net::Settings settings;
    settings.parallel = 4;
    settings.connectTimeout = 3000ms;
    settings.stallTimeout = 3000ms;
    settings.retries = 1;
    settings.retryDelay = 10ms;
    settings.maxRetryDelay = 20ms;
    settings.retryJitter = 0;
    settings.progressInterval = 0ms;
    return settings;
}

// The mapping of src/engine/installlayout.h, written again here so the test does not take the
// installer's word for where a file goes.
QString targetOf(const QByteArray &source)
{
    const QByteArray data = "Hearthstone.app/Contents/Resources/Data/";
    if (source.startsWith(data))
        return QStringLiteral("Bin/Hearthstone_Data/") + QString::fromUtf8(source.mid(data.size()));
    if (source == "Hearthstone.app/Contents/Resources/PlayerIcon.icns")
        return QStringLiteral("Bin/Hearthstone_Data/Resources/PlayerIcon.icns");
    if (source.startsWith("Hearthstone.app/") || source.startsWith("Hearthstone Beta Launcher.app/"))
        return {};
    return QString::fromUtf8(source);
}

bool selected(const SyntheticFile &file)
{
    return file.tags.contains("OSX") && file.tags.contains("enUS") && file.tags.contains("Production");
}

const QByteArray pngBytes = QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray(3000, 'p');

// The real stand-ins bin/build made (the stand-in installer reads their ELF
// exports), and one import they cover, which the synthetic game's
// Assembly-CSharp.dll makes (its coverage check reads the game's DLLs).
const QString &standInsDir()
{
    static const QString dir = [] {
        const QString found = builtStandIns();
        if (found.isEmpty())
            qFatal("no built stand-ins: run bin/build (it makes <build>/stubs) or set TAVERN_STUBS_DIR");
        return found;
    }();
    return dir;
}

const SyntheticImport &covered()
{
    static const SyntheticImport import = [] {
        const auto found = coveredImport(standInsDir());
        if (!found)
            qFatal("the built stand-ins in %s export nothing", qPrintable(standInsDir()));
        return *found;
    }();
    return import;
}

// The libraries of the built set: the stand-ins and the defaults library.
int standInCount()
{
    QFile file(standInsDir() + QStringLiteral("/manifest.json"));
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    const QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object();
    return int(manifest.value(QStringLiteral("libraries")).toObject().size()) + (manifest.contains(QStringLiteral("defaults")) ? 1 : 0);
}

// Tavern's own files in a launchable install: the six player files, the
// stand-ins, their record and the icon.
qint64 partsCount()
{
    return 6 + standInCount() + 1 + 1;
}

QList<SyntheticFile> firstFiles()
{
    const QByteArray shared = randomBytes(30000, 7);
    return {
        {"Hearthstone.app/Contents/Resources/Data/globalgamemanagers", serializedFile(unityVersion, 3000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll", managedAssembly({covered()}, 200000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/mscorlib.dll", managedAssembly({}, 90000)},
        {"Hearthstone.app/Contents/Resources/Data/sharedassets1.assets", shared},
        {"Hearthstone.app/Contents/Resources/Data/sharedassets2.assets", shared},
        {"Hearthstone.app/Contents/Resources/PlayerIcon.icns", icnsWith(pngBytes)},
        {"Hearthstone.app/Contents/MacOS/Hearthstone", "a macOS program the install leaves out"},
        {"Hearthstone Beta Launcher.app/Contents/PkgInfo", "APPL????"},
        {"BlizzardBrowser/BlizzardBrowser.app/Contents/PkgInfo", "APPL????"},
        {"Data/OSX/cards0.unity3d", randomBytes(600000, 3)},
        {"Data/OSX/cards1.unity3d", randomBytes(70000, 4)},
        {"Data/OSX/changed.unity3d", randomBytes(120000, 5)},
        {"Data/OSX/gone.unity3d", randomBytes(50000, 6)},
        {"Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", {"OSX", "enUS", "Production"}, true},
        {"Strings/deDE/GLOBAL.txt", "GLOBAL_OK\tOK (de)\n", {"OSX", "deDE", "Production"}},
        {"Data/Win/cards0.unity3d", randomBytes(40000, 8), {"Windows", "enUS", "Production"}},
    };
}

// The update: one file changed, one removed, two added (one loose), one
// Managed DLL changed, the rest unchanged; a new path for content that is
// already installed (copied, not fetched).
QList<SyntheticFile> secondFiles()
{
    QList<SyntheticFile> files;
    for (const SyntheticFile &file : firstFiles()) {
        if (file.path == "Data/OSX/gone.unity3d")
            continue;
        SyntheticFile copy = file;
        if (file.path == "Data/OSX/changed.unity3d")
            copy.content = randomBytes(130000, 50);
        if (file.path == "Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll")
            copy.content = managedAssembly({covered()}, 210000);
        files.append(copy);
    }
    files.append({"Data/OSX/new.unity3d", randomBytes(80000, 52)});
    files.append({"Strings/enUS/NEW.txt", "NEW\tnew\n", {"OSX", "enUS", "Production"}, true});
    files.append({"Data/OSX/cards1-copy.unity3d", randomBytes(70000, 4)});
    return files;
}

// The six player files with a Mono config that has a <configuration>
// element, as the real one does.
QList<CpioItem> playerItemsWithConfig(const QByteArray &tag)
{
    QList<CpioItem> items = playerItems(tag);
    for (CpioItem &item : items)
        if (item.name == "./Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config")
            item.data = "<?xml version=\"1.0\"?>\n<configuration>\n\t<dllmap dll=\"i:cygwin1.dll\" target=\"libc.so.6\" os=\"!windows\" />\n"
                        "\t<!-- " + tag + " -->\n</configuration>\n";
    return items;
}

QByteArray unityApiPath()
{
    return "/unity/editor/release/v1/releases?version=" + QByteArray(unityVersion);
}

QByteArray unityPackagePath()
{
    return "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-" + QByteArray(unityVersion) + ".pkg";
}

// One test's world: the server, the two builds, the stand-ins, the paths.
struct World {
    TestServer server;
    QTemporaryDir root;
    SyntheticBuild first;
    SyntheticBuild second;
    QByteArray package;
    QString standIns;

    World()
    {
        if (!server.listen() || !root.isValid())
            qFatal("no test server or temporary directory");
        first = makeBuild(firstFiles(), QStringLiteral("1.0.0.100"), 100);
        second = makeBuild(secondFiles(), QStringLiteral("1.0.1.101"), 101, &first);
        serveBuild(server, first);
        package = playerPackage(playerItemsWithConfig("A"));
        const QString url = server.base().toString() + QString::fromLatin1(unityPackagePath());
        server.route(unityApiPath(), Script{200, apiAnswer(QLatin1String(unityVersion), url, package.size(),
                                                           QCryptographicHash::hash(package, QCryptographicHash::Md5))});
        server.route(unityPackagePath(), Script{200, package});
        standIns = standInsDir();
    }

    QString game() const { return root.filePath(QStringLiteral("games/hs")); }
    QString store() const { return root.filePath(QStringLiteral("store")); }
    QString side() const { return root.filePath(QStringLiteral("games/.hs.tavern")); }

    InstallSettings settings() const
    {
        InstallSettings s;
        s.gameDir = game();
        s.storeRoot = store();
        s.network.patchService = {server.base()};
        s.network.cdnMirrors = {server.base()};
        s.network.settings = quick();
        s.fetch.progressIntervalMs = 0;
        s.standInsDir = standIns;
        s.unity.apiBase = server.base();
        s.unity.allowHttp = true;
        s.unity.network = quick();
        return s;
    }

    QList<QByteArray> contentPaths() const
    {
        QList<QByteArray> paths = second.archives.keys();
        for (auto it = second.objects.cbegin(); it != second.objects.cend(); ++it)
            if (it->loose)
                paths.append(it->path);
        for (auto it = first.objects.cbegin(); it != first.objects.cend(); ++it)
            if (it->loose && !paths.contains(it->path))
                paths.append(it->path);
        return paths;
    }
    ContentTraffic traffic() const { return contentTraffic(server, second, contentPaths()); }
};

// Where the server's request log stood, per content path.
using Mark = QHash<QByteArray, int>;

Mark markOf(const World &world)
{
    Mark mark;
    for (const QByteArray &path : world.contentPaths())
        mark.insert(path, world.server.hitCount(path));
    return mark;
}

// The objects (content keys) requested since `mark`: one request is one
// object, since no two members of an archive lie back to back.
QStringList requestedSince(const World &world, const Mark &mark)
{
    QStringList keys;
    for (const QByteArray &path : world.contentPaths()) {
        const QList<Hit> hits = world.server.hits(path);
        for (qsizetype i = mark.value(path); i < hits.size(); ++i) {
            const qint64 offset = hits.at(i).range.startsWith("bytes=") ? hits.at(i).range.mid(6).split('-').at(0).toLongLong() : 0;
            QString found;
            for (const SyntheticBuild *build : {&world.first, &world.second})
                for (auto it = build->objects.cbegin(); it != build->objects.cend(); ++it)
                    if (it->path == path && qint64(it->offset) == offset)
                        found = it.key();
            keys.append(found.isEmpty() ? QStringLiteral("unknown ") + QString::fromLatin1(path) : found);
        }
    }
    return keys;
}

// The objects proven on disk while a run is unfinished: in the store's
// content area, or placed in the staged tree.
QSet<QString> provenOnDisk(const World &world)
{
    QSet<QString> keys;
    QDirIterator store(world.store() + QStringLiteral("/content"), QDir::Files, QDirIterator::Subdirectories);
    while (store.hasNext())
        keys.insert(QFileInfo(store.next()).fileName());
    QDirIterator staged(world.side() + QStringLiteral("/next"), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (staged.hasNext())
        keys.insert(md5Hex(readFile(staged.next())));
    return keys;
}

// A run was interrupted after `before`, then finished after `between`: no
// object proven at the interruption was fetched again, every needed object
// was fetched, and (when nothing was in flight at the interruption) each
// exactly once.
void checkNoRefetch(const World &world, const Mark &before, const Mark &between, const QSet<QString> &proven,
                    const QList<SyntheticObject> &needed, bool exact, const QString &label)
{
    // An interruption while placing leaves proven objects behind, so the
    // check below has something to protect.
    if (!exact) {
        int kept = 0;
        for (const SyntheticObject &object : needed)
            kept += proven.contains(toHex(object.contentKey)) ? 1 : 0;
        QVERIFY2(kept > 0, qPrintable(label + QStringLiteral(": no proven object was left to reuse")));
    }
    const QStringList again = requestedSince(world, between);
    for (const QString &key : again)
        QVERIFY2(!proven.contains(key), qPrintable(label + QStringLiteral(": fetched again although proven: ") + key));
    const QStringList all = requestedSince(world, before);
    for (const SyntheticObject &object : needed)
        QVERIFY2(all.contains(toHex(object.contentKey)), qPrintable(label + QStringLiteral(": never fetched")));
    if (exact)
        QVERIFY2(all.size() == needed.size(), qPrintable(label + QStringLiteral(": %1 requests for %2 objects").arg(all.size()).arg(needed.size())));
    for (const QString &key : all)
        QVERIFY2(!key.startsWith(QLatin1String("unknown")), qPrintable(label + u' ' + key));
}

// Every selected file of `build` is in `game` under its target with
// the content the manifest names, and nothing dropped or unselected is.
void checkBlizzardFiles(const QString &game, const SyntheticBuild &build)
{
    for (const SyntheticFile &file : build.files) {
        const QString target = targetOf(file.path);
        if (!selected(file) || target.isEmpty()) {
            if (!target.isEmpty())
                QVERIFY2(!QFileInfo::exists(game + u'/' + target), qPrintable(target));
            continue;
        }
        const QString path = game + u'/' + target;
        QVERIFY2(QFileInfo(path).isFile(), qPrintable(target));
        QCOMPARE(md5Hex(readFile(path)), toHex(md5Of(file.content)));
        QCOMPARE(modeOf(path), 0644u);
    }
    QVERIFY(!QFileInfo::exists(game + QStringLiteral("/Hearthstone.app")));
    QVERIFY(!QFileInfo::exists(game + QStringLiteral("/Hearthstone Beta Launcher.app")));
}

int contentFilesOf(const SyntheticBuild &build)
{
    int count = 0;
    for (const SyntheticFile &file : build.files)
        count += selected(file) && !targetOf(file.path).isEmpty() ? 1 : 0;
    return count;
}

QSet<QString> distinctSelectedKeys(const SyntheticBuild &build)
{
    QSet<QString> keys;
    for (const SyntheticFile &file : build.files)
        if (selected(file) && !targetOf(file.path).isEmpty())
            keys.insert(toHex(md5Of(file.content)));
    return keys;
}

quint64 encodedBytes(const QList<SyntheticObject> &objects)
{
    quint64 total = 0;
    for (const SyntheticObject &object : objects)
        total += object.encodedSize;
    return total;
}

// The new objects of `build` the selection needs.
QList<SyntheticObject> neededNewObjects(const SyntheticBuild &build, const SyntheticBuild &earlier)
{
    const QSet<QString> keys = distinctSelectedKeys(build);
    QList<SyntheticObject> list;
    for (const SyntheticObject &object : build.newObjects(earlier))
        if (keys.contains(toHex(object.contentKey)))
            list.append(object);
    return list;
}

QList<SyntheticObject> neededObjects(const SyntheticBuild &build)
{
    const QSet<QString> keys = distinctSelectedKeys(build);
    QList<SyntheticObject> list;
    for (auto it = build.objects.cbegin(); it != build.objects.cend(); ++it)
        if (keys.contains(it.key()))
            list.append(*it);
    return list;
}

// Runs the tavern command; `onLine` sees each line of standard output and
// may return true to send `signal` to the process.
struct CommandRun {
    int exitCode = -1;
    bool crashed = false;
    QStringList out;
    QString err;
};

CommandRun runTavern(const QStringList &arguments, const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment(),
                     const std::function<bool(const QString &)> &onLine = {}, int signal = SIGINT)
{
    CommandRun result;
    QProcess process;
    process.setProcessEnvironment(environment);
    QEventLoop loop;
    QString pending;
    bool signalled = false;
    QObject::connect(&process, &QProcess::readyReadStandardOutput, &loop, [&] {
        pending += QString::fromUtf8(process.readAllStandardOutput());
        qsizetype end = 0;
        while ((end = pending.indexOf(u'\n')) >= 0) {
            const QString line = pending.left(end);
            pending.remove(0, end + 1);
            result.out.append(line);
            if (onLine && !signalled && onLine(line)) {
                signalled = true;
                ::kill(pid_t(process.processId()), signal);
            }
        }
    });
    QObject::connect(&process, &QProcess::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(60s, &loop, &QEventLoop::quit);
    process.start(QStringLiteral(TAVERN_BINARY), arguments);
    if (!process.waitForStarted(10000))
        return result;
    loop.exec();
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(5000);
    }
    result.out.append(QString::fromUtf8(process.readAllStandardOutput()).split(u'\n', Qt::SkipEmptyParts));
    result.err = QString::fromUtf8(process.readAllStandardError());
    result.crashed = process.exitStatus() == QProcess::CrashExit;
    result.exitCode = process.exitCode();
    return result;
}

QStringList cliArguments(const World &world, const QString &command = QStringLiteral("install"))
{
    return {command,
            QStringLiteral("--game-dir"),
            world.game(),
            QStringLiteral("--store"),
            world.store(),
            QStringLiteral("--patch-url"),
            world.server.base().toString(),
            QStringLiteral("--cdn-url"),
            world.server.base().toString(),
            QStringLiteral("--unity-api"),
            world.server.base().toString(),
            QStringLiteral("--stand-ins"),
            world.standIns};
}

// Binds the result once: QVERIFY2 evaluates its message even on success.
#define VERIFY_OK(expression)                                                                                    \
    do {                                                                                                         \
        const auto &verifyOk = (expression);                                                                     \
        QVERIFY2(verifyOk.ok(), verifyOk.ok() ? "" : qPrintable(verifyOk.error().message));                     \
    } while (false)

#define VERIFY_INSTALLED(outcome)                                                                                \
    do {                                                                                                         \
        const auto &installed = (outcome);                                                                       \
        QVERIFY2(installed.ok(), qPrintable(installed.error.message));                                          \
    } while (false)

// Everything beside the game directory (in games/ but not games/hs), with
// the contents of directories, as paths relative to games/; empty when
// nothing is there.
QStringList besideTheGame(const World &world)
{
    QStringList found;
    const QDir games(QFileInfo(world.game()).absolutePath());
    const auto filter = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
    for (const QFileInfo &entry : games.entryInfoList(filter, QDir::Name)) {
        if (entry.fileName() == QLatin1String("hs"))
            continue;
        found.append(entry.fileName() + (entry.isDir() ? QStringLiteral("/") : QString()));
        if (!entry.isDir() || entry.isSymLink())
            continue;
        QDirIterator inside(entry.filePath(), filter, QDirIterator::Subdirectories);
        while (inside.hasNext()) {
            const QFileInfo file(inside.next());
            found.append(games.relativeFilePath(file.filePath())
                         + (file.isDir() ? QStringLiteral("/") : QStringLiteral(" (%1 bytes)").arg(file.size())));
        }
    }
    found.sort();
    return found;
}

#define VERIFY_NOTHING_BESIDE(world, label)                                                                      \
    do {                                                                                                         \
        const QStringList leftBeside = besideTheGame(world);                                                     \
        QVERIFY2(leftBeside.isEmpty(), qPrintable(QString(label) + QStringLiteral(": left beside the game directory: ") \
                                                  + leftBeside.join(QStringLiteral(", "))));                     \
    } while (false)

// The game directory holds exactly `build`, judged from outside: its files,
// and tavern verify (no repair) finding nothing wrong.
void checkInstalledBuild(const World &world, const SyntheticBuild &build)
{
    checkBlizzardFiles(world.game(), build);
    const auto state = readInstallState(world.game());
    QVERIFY(state && state->has_value());
    QCOMPARE((*state)->version, build.versionsName);
    VerifySettings verify;
    verify.install = world.settings();
    verify.repair = false;
    const VerifyOutcome checked = verifyGame(verify);
    QVERIFY2(checked.ok(), qPrintable(checked.error.message));
    const QString first = checked.report->problems.isEmpty() ? QString() : checked.report->problems.front().kind + u' ' + checked.report->problems.front().path;
    QVERIFY2(checked.report->problems.isEmpty(), qPrintable(first));
}

} // namespace

class TestInstall : public QObject {
    Q_OBJECT

private slots:
    void firstInstallMatchesTheManifest();
    void standInsMatchStubgen();
    void stateFileRoundTrip();
    void verifyFetchesNothing();
    void damagedFilesAreFetchedAgain();
    void updateFetchesOnlyTheDifference();
    void reinstallIsUpToDate();
    void interruptedFirstInstallLeavesNothing();
    void interruptedUpdateKeepsThePreviousInstall();
    void killedCommandKeepsAWorkingInstall();
    void ctrlCCancelsCleanly();
    void sigtermStopsAnInstallWithWholeJsonLines();
    void ctrlCStopsARepairingVerify();
    void secondSignalEndsTheProcessTheDefaultWay();
    void ctrlCStopsTheStatusCheck();
    void cancelTokenStopsTheDownload();
    void recoveryRolls();
    void fallbackSwitchRollsBack();
    void onlyAndDryRun();
    void jsonProgressLines();
    void ensurePlayerCanBeCancelled();
    void verifyRepairsStandInsAndTheBlockWithoutDownloads();
    void addedImportsGetDefaultAnswers();
    void standInsWithoutDefaultsAreRefused();
    void newStandInsMakeATransaction();
    void theLockKeepsInstallsAwayFromTheGame();
    void killedInThePlayerPhaseLeavesNothingOnceFinished();
    void finishedRunsClearWhatEarlierRunsLeft();
    void aGameLeftRunningKeepsTheInstallOut();
    // Dry runs, links, special files, the store's place and resuming.
    void aDryRunWritesNothing();
    void recoveryLeavesForeignTreesAlone();
    void linksInTheGameTreeAreNotFollowed();
    void aLinkInPlaceOfTheCacheIsNotFollowed();
    void verifyFindsWhatTheLaunchCheckFinds();
    void aStateWithoutItsFileListIsDamage();
    void adoptionKeepsModesAndRefusesOddEntries();
    void resumeProvesWhatItReuses();
    void storeAndGameMustBeApart();
    void tokenChangesDuringAnUpdateAreKept();
    void aLoginDuringTheFirstInstallIsKept();
    // The user's own changes during an update, and what the swap may touch.
    void myChangesDuringAPausedUpdateWin();
    void theSwitchProvesWhatItReplaces();
    void theRootKeepsItsModeAndAccessLists();
    void removalsInTheStagedTreeDoNotFollowLinks();
    void aDamagedSharedFileIsFetchedAgain();
    void anOldStyleInterruptedSwitchIsRolledBack();
    void aPartialStateThatLostItsRowsIsDamage();
    void aDamagedClientConfigIsRepairedKeepingMyLines();
    void cancellingStopsTheMetadataRequests();
    void theKillTestDriverEmptiesOnlyItsOwnDirectory();
    void myFilesUnderTavernAndPluginsAreReconciled();
    void theSwitchPublishesOnlyTheTreeItStaged();
    void aCacheOfMineBesideTheGameIsLeftAlone();
    void aKillWhileTheCacheGetsItsRecordIsResumed();
    void aCacheLeftWithoutItsRecordIsTakenOnlyWhenProvablyMine();
    void theStagedTreeIsPrivateFromItsFirstEntry();
    void aLegacyEmptySelectionIsSound();
    void aStateThatLostItsRowsIsRepairedAsRecorded();
    void anOldStyleSwitchWithItsStagedTreeIsResumed();
    void verifyWithoutRepairChangesNothing();
    void aStagedTreeSwappedAwayMidwayReceivesNothing();
    // Progress while files are checked.
    void aCheckReportsItsProgressAtABoundedRate();
    void aCheckStopsWhileItHashes();
    void ctrlCStopsADeepCheckWhileItHashes();
    // Timing, only when asked for (TAVERN_INSTALL_BENCH).
    void benchmarkAFullInstallFromAWarmStore();
};

void TestInstall::firstInstallMatchesTheManifest()
{
    World world;
    const InstallOutcome outcome = installGame(world.settings());
    VERIFY_INSTALLED(outcome);
    const InstallReport &report = *outcome.report;
    QVERIFY(report.firstInstall);
    QCOMPARE(report.version, QStringLiteral("1.0.0.100"));
    QCOMPARE(report.files, contentFilesOf(world.first));
    QCOMPARE(report.fetchObjects, qint64(distinctSelectedKeys(world.first).size()));
    // Two paths share one object; the second is a local copy.
    QCOMPARE(report.fetchedFiles, report.files);
    QCOMPARE(report.unityAction, QStringLiteral("installed"));
    checkBlizzardFiles(world.game(), world.first);
    QVERIFY(inodeOf(world.game() + QStringLiteral("/Bin/Hearthstone_Data/sharedassets1.assets"))
            != inodeOf(world.game() + QStringLiteral("/Bin/Hearthstone_Data/sharedassets2.assets")));

    // Tavern's parts: the player with its modes, the stand-ins with
    // 0755, the dllmap block, client.config, the icon.
    for (std::size_t i = 0; i < unity::playerFiles.size(); ++i)
        QCOMPARE(readFile(world.game() + u'/' + QLatin1String(unity::playerFiles[i].target)).isEmpty(), false);
    QCOMPARE(modeOf(world.game() + QStringLiteral("/Bin/Hearthstone.x86_64")), 0755u);
    QCOMPARE(modeOf(world.game() + QStringLiteral("/Bin/UnityPlayer.so")), 0755u);
    QCOMPARE(modeOf(world.game() + QStringLiteral("/Bin/Hearthstone_Data/Plugins/libCoreFoundation.so")), 0755u);
    QCOMPARE(readFile(world.game() + QStringLiteral("/Bin/Hearthstone_Data/Plugins/libNativeApiMac.so")),
             readFile(world.standIns + QStringLiteral("/lib/libNativeApiMac.so")));
    const QByteArray config = readFile(world.game() + u'/' + QLatin1String(unity::monoConfigTarget));
    QVERIFY(config.contains("<configuration>\n\t<!-- tavern stand-ins: begin"));
    QVERIFY(config.contains("target=\"CoreFoundation\""));
    QCOMPARE(readFile(world.game() + QStringLiteral("/client.config")),
             QByteArray("Aurora.ClientCheck=false\nAurora.Env.Override=1\nAurora.Env=eu.actual.battle.net\nLocalization.Locale=enUS\n"));
    QCOMPARE(readFile(world.game() + QStringLiteral("/Bin/Hearthstone_Data/Resources/UnityPlayer.png")), pngBytes);
    // The player's own check still passes with the changed config.
    const auto marker = unity::readPlayerMarker(world.game());
    QVERIFY(marker.ok());
    QVERIFY(unity::checkInstalledPlayer(world.game(), *marker).ok());

    // The state names every file; nothing is left beside the game
    // directory, and the store holds no content, only the build's metadata.
    const auto state = readInstallState(world.game());
    QVERIFY(state && state->has_value());
    QCOMPARE((*state)->generation, 1);
    QCOMPARE((*state)->unityVersion, QLatin1String(unityVersion));
    QCOMPARE((*state)->files.size(), contentFilesOf(world.first) + partsCount());
    // The launch check reads the stand-in installer's record: an install
    // made by the installer is launchable (here without a token, as the
    // self-test starts it).
    const launch::PreflightReport preflight = launch::checkLaunchable(world.game(), launch::LaunchPurpose::SelfTest);
    QVERIFY2(preflight.launchable(), preflight.launchable() ? "" : qPrintable(preflight.problems.front().message));
    QCOMPARE(preflight.standIns, standInCount());
    QCOMPARE(preflight.nativeImports, 1);
    QVERIFY(!QFileInfo::exists(world.side()));
    QVERIFY(!QFileInfo::exists(world.game() + QStringLiteral("/.tavern/staging.json")));
    auto store = ObjectStore::open(world.store());
    QVERIFY(store.ok());
    QCOMPARE(store->usage()->content.objects, 0);
    QCOMPARE(store->usage()->config.objects, 2);
    QCOMPARE(report.storeContentBytes, 0);
}

void TestInstall::standInsMatchStubgen()
{
    // stubs/stubgen.py install on one copy, the stand-in installer on
    // another: the same libraries and the same config bytes (stubgen.py
    // needs Plugins/ to exist; Tavern makes it). Tavern also writes its
    // record, which stubgen.py does not, and keeps a CRLF config's bytes
    // where stubgen.py would rewrite the line ends, so the config here has
    // the package's LF ends.
    QTemporaryDir dir;
    const QByteArray config = "<?xml version=\"1.0\"?>\n<configuration>\n\t<dllmap dll=\"x\" target=\"y\"/>\n</configuration>\n";
    for (const QString &copy : {QStringLiteral("python"), QStringLiteral("tavern")}) {
        QVERIFY(writeFile(dir.filePath(copy + u'/' + QLatin1String(unity::monoConfigTarget)), config));
        QVERIFY(writeFile(dir.filePath(copy + QStringLiteral("/Bin/Hearthstone_Data/Managed/Assembly-CSharp.dll")), managedAssembly({covered()})));
    }
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("python/") + QLatin1String(launch::pluginsDir))));
    QByteArray previous;
    for (int round = 0; round < 2; ++round) {
        QProcess python;
        python.start(QStringLiteral("python3"), {QStringLiteral("-I"), QStringLiteral(TAVERN_SOURCE_ROOT "/stubs/stubgen.py"),
                                                 QStringLiteral("install"), standInsDir(), dir.filePath(QStringLiteral("python"))});
        QVERIFY(python.waitForFinished(30000));
        QCOMPARE(python.exitCode(), 0);
        const auto ours = launch::installStandIns(standInsDir(), dir.filePath(QStringLiteral("tavern")));
        QVERIFY2(ours.ok(), ours.ok() ? "" : qPrintable(ours.failure().message));
        QCOMPARE(int(ours->installed.libraries.size()), standInCount());
        QStringList expected = treeOf(dir.filePath(QStringLiteral("python")));
        expected.append(QLatin1String(launch::standInMarkerName));
        expected.sort();
        QCOMPARE(treeOf(dir.filePath(QStringLiteral("tavern"))), expected);
        for (const QString &file : treeOf(dir.filePath(QStringLiteral("python"))))
            QCOMPARE(readFile(dir.filePath(QStringLiteral("tavern/") + file)), readFile(dir.filePath(QStringLiteral("python/") + file)));
        // Running it twice changes nothing.
        const QByteArray now = readFile(dir.filePath(QStringLiteral("tavern/") + QLatin1String(unity::monoConfigTarget)));
        if (round == 1)
            QCOMPARE(now, previous);
        previous = now;
        // The block comes out byte for byte.
        QCOMPARE(unity::withoutDllmapBlock(now).value(), config);
    }
}

void TestInstall::stateFileRoundTrip()
{
    InstallState state;
    state.generation = 4;
    state.transaction = QStringLiteral("00ff");
    state.product = QStringLiteral("hsb");
    state.region = QStringLiteral("eu");
    state.locale = QStringLiteral("enUS");
    state.version = QStringLiteral("1.2.3");
    state.buildId = 4000000000u;
    state.buildConfig = md5Of("b");
    state.cdnConfig = md5Of("c");
    state.only = {QStringLiteral("Bin/")};
    state.files.append(StateFile{QStringLiteral("Bin/a b.dll"), 12345678901ull, md5Of("x"), 1764423456123456789ll, 0644, FileOrigin::Blizzard});
    state.files.append(StateFile{QStringLiteral("Bin/UnityPlayer.so"), 1, md5Of("y"), 5, 0755, FileOrigin::UnityPlayer});
    const auto parsed = parseState(serializeState(state));
    VERIFY_OK(parsed);
    QCOMPARE(serializeState(*parsed), serializeState(state));
    QCOMPARE(parsed->files.at(0).mtimeNs, 1764423456123456789ll);
    QCOMPARE(parsed->files.at(0).size, 12345678901ull);
    // A path that would leave the directory, and a broken file: refused.
    QByteArray evil = serializeState(state);
    evil.replace("Bin/a b.dll", "../escape");
    QCOMPARE(parseState(evil).ok(), false);
    QCOMPARE(parseState(serializeState(state).chopped(20)).ok(), false);
    // Written atomically: a leftover part file of a crashed write is ignored.
    QTemporaryDir dir;
    QVERIFY(writeFile(dir.filePath(QStringLiteral(".tavern/install.json.tavern-part")), "half a state"));
    QVERIFY(writeInstallState(dir.path(), state).ok());
    const auto read = readInstallState(dir.path());
    QVERIFY(read.ok() && read->has_value());
    QCOMPARE((*read)->buildId, 4000000000u);
    QCOMPARE(treeOf(dir.path()), QStringList{QStringLiteral(".tavern/install.json")});
}

void TestInstall::verifyFetchesNothing()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const int hitsBefore = int(world.server.hits("/hsb/versions").size() + world.server.hits("/hsb/cdns").size());
    const ContentTraffic before = world.traffic();
    for (const bool deep : {false, true}) {
        VerifySettings settings;
        settings.install = world.settings();
        settings.deep = deep;
        const VerifyOutcome outcome = verifyGame(settings);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QVERIFY(outcome.report->problems.isEmpty());
        QVERIFY(!outcome.report->repair);
        QCOMPARE(outcome.report->checked, qint64(contentFilesOf(world.first) + partsCount()));
        QCOMPARE(outcome.report->fast, deep ? 0 : outcome.report->checked);
        QCOMPARE(outcome.report->hashed, deep ? outcome.report->checked : 0);
    }
    // Not one request: not even the version tables.
    QCOMPARE(int(world.server.hits("/hsb/versions").size() + world.server.hits("/hsb/cdns").size()), hitsBefore);
    QCOMPARE(world.traffic().requests, before.requests);
    // Same bytes, new time: hashed once, then the time is recorded.
    const QString touched = world.game() + QStringLiteral("/Data/OSX/cards0.unity3d");
    QFile file(touched);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
    file.close();
    VerifySettings settings;
    settings.install = world.settings();
    VerifyOutcome outcome = verifyGame(settings);
    QVERIFY(outcome.ok());
    QCOMPARE(outcome.report->touched, 1);
    QVERIFY(outcome.report->stateRefreshed);
    outcome = verifyGame(settings);
    QCOMPARE(outcome.report->hashed, 0);
    QCOMPARE(world.traffic().requests, before.requests);
}

void TestInstall::damagedFilesAreFetchedAgain()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString game = world.game();
    const QString cards0 = game + QStringLiteral("/Data/OSX/cards0.unity3d");
    const QString cards1 = game + QStringLiteral("/Data/OSX/cards1.unity3d");
    const QString strings = game + QStringLiteral("/Strings/enUS/GLOBAL.txt");
    const QString standIn = game + QStringLiteral("/Bin/Hearthstone_Data/Plugins/libCoreFoundation.so");
    const quint64 untouchedInode = inodeOf(game + QStringLiteral("/Bin/Hearthstone_Data/Managed/mscorlib.dll"));

    // 1. A byte changed (the time changes with it), a file deleted, a
    // stand-in damaged: the fast check finds all three.
    QByteArray bytes = readFile(cards0);
    bytes[1000] = char(bytes.at(1000) ^ 1);
    QVERIFY(writeFile(cards0, bytes));
    QVERIFY(QFile::remove(strings));
    QVERIFY(writeFile(standIn, "broken"));
    const ContentTraffic before = world.traffic();
    const int packageHits = world.server.hitCount(unityPackagePath());
    VerifySettings settings;
    settings.install = world.settings();
    settings.repair = false;
    VerifyOutcome outcome = verifyGame(settings);
    QVERIFY(outcome.ok());
    QCOMPARE(outcome.report->problems.size(), 3);
    QStringList kinds;
    for (const FileProblem &problem : outcome.report->problems)
        kinds << problem.kind + u':' + problem.path;
    kinds.sort();
    QCOMPARE(kinds, (QStringList{QStringLiteral("content:Data/OSX/cards0.unity3d"), QStringLiteral("missing:Strings/enUS/GLOBAL.txt"),
                                 QStringLiteral("size:Bin/Hearthstone_Data/Plugins/libCoreFoundation.so")}));
    // Nothing was written without repair.
    QCOMPARE(readFile(standIn), QByteArray("broken"));

    settings.repair = true;
    outcome = verifyGame(settings);
    QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
    QVERIFY(outcome.report->repair);
    checkInstalledBuild(world, world.first);
    QCOMPARE(readFile(standIn), readFile(world.standIns + QStringLiteral("/lib/libCoreFoundation.so")));
    // Exactly the two damaged objects came over the network, the stand-in
    // from the built directory, the player not at all; the rest stayed the
    // same inodes.
    const ContentTraffic after = world.traffic();
    QCOMPARE(after.requests - before.requests, 2);
    const SyntheticObject &object0 = world.first.objects.value(toHex(md5Of(randomBytes(600000, 3))));
    const SyntheticObject &object1 = world.first.objects.value(toHex(md5Of(QByteArray("GLOBAL_OK\tOK\n"))));
    QCOMPARE(after.bytes - before.bytes, qint64(object0.encodedSize + object1.encodedSize));
    QCOMPARE(world.server.hitCount(unityPackagePath()), packageHits);
    QCOMPARE(inodeOf(game + QStringLiteral("/Bin/Hearthstone_Data/Managed/mscorlib.dll")), untouchedInode);

    // 2. A byte changed with the old time put back: the fast check cannot
    // see it, --deep does.
    struct stat status{};
    QVERIFY(::lstat(QFile::encodeName(cards1).constData(), &status) == 0);
    bytes = readFile(cards1);
    bytes[10] = char(bytes.at(10) ^ 1);
    QFile file(cards1);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QCOMPARE(file.write(bytes), bytes.size());
    file.close();
    const struct timespec times[2] = {status.st_atim, status.st_mtim};
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(cards1).constData(), times, AT_SYMLINK_NOFOLLOW) == 0);
    settings.repair = false;
    outcome = verifyGame(settings);
    QVERIFY(outcome.ok());
    QCOMPARE(outcome.report->problems.size(), 0);
    settings.deep = true;
    settings.repair = true;
    outcome = verifyGame(settings);
    QVERIFY(outcome.ok());
    QCOMPARE(outcome.report->problems.size(), 1);
    QCOMPARE(outcome.report->problems.front().path, QStringLiteral("Data/OSX/cards1.unity3d"));
    QCOMPARE(outcome.report->repair->fetchObjects, 1);
    checkInstalledBuild(world, world.first);
}

void TestInstall::updateFetchesOnlyTheDifference()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString game = world.game();
    // What the user and the game add: kept across the update.
    QVERIFY(writeFile(game + QStringLiteral("/token"), "not a real token"));
    QVERIFY(writeFile(game + QStringLiteral("/Logs/hearthstone.log"), "a log line\n"));
    QVERIFY(QDir().mkpath(game + QStringLiteral("/Cache/empty")));
    QFile config(game + QStringLiteral("/client.config"));
    QVERIFY(config.open(QIODevice::Append));
    config.write("Aurora.Port=1119\n");
    config.close();
    QHash<QString, quint64> inodes;
    for (const QString &path : treeOf(game))
        inodes.insert(path, inodeOf(game + u'/' + path));
    // The install made the token's link, so the token went beside the
    // directory (tokenplace.h).
    const quint64 tokenInode = inodeOf(game::tokenStorePath(game));
    QVERIFY(tokenInode != 0);

    serveBuild(world.server, world.second);
    const ContentTraffic before = world.traffic();
    const int packageHits = world.server.hitCount(unityPackagePath());
    const InstallOutcome outcome = installGame(world.settings());
    VERIFY_INSTALLED(outcome);
    const InstallReport &report = *outcome.report;
    QCOMPARE(report.version, QStringLiteral("1.0.1.101"));
    checkInstalledBuild(world, world.second);

    // Only the difference: one request per new object (none of them are
    // neighbours in their archive), exactly their encoded bytes.
    const QList<SyntheticObject> fresh = neededNewObjects(world.second, world.first);
    QCOMPARE(fresh.size(), 4);
    const ContentTraffic after = world.traffic();
    QCOMPARE(after.requests - before.requests, int(fresh.size()));
    QCOMPARE(quint64(after.bytes - before.bytes), encodedBytes(fresh));
    QCOMPARE(report.fetchObjects, qint64(fresh.size()));
    QCOMPARE(report.removed, 1);
    QCOMPARE(report.copiedLocally, 1); // cards1-copy.unity3d, from cards1
    QCOMPARE(world.server.hitCount(unityPackagePath()), packageHits);
    QCOMPARE(report.unityAction, QStringLiteral("already-installed"));

    // Unchanged files are the same inodes (hard links, nothing copied);
    // changed ones are new; the removed one is gone; the user's files stay.
    QCOMPARE(inodeOf(game + QStringLiteral("/Data/OSX/cards0.unity3d")), inodes.value(QStringLiteral("Data/OSX/cards0.unity3d")));
    QCOMPARE(inodeOf(game + QStringLiteral("/Bin/UnityPlayer.so")), inodes.value(QStringLiteral("Bin/UnityPlayer.so")));
    QVERIFY(inodeOf(game + QStringLiteral("/Data/OSX/changed.unity3d")) != inodes.value(QStringLiteral("Data/OSX/changed.unity3d")));
    QVERIFY(!QFileInfo::exists(game + QStringLiteral("/Data/OSX/gone.unity3d")));
    // The token is untouched beside the directory and the game reads it
    // through the link.
    QCOMPARE(readFile(game + QStringLiteral("/token")), QByteArray("not a real token"));
    QCOMPARE(inodeOf(game::tokenStorePath(game)), tokenInode);
    QCOMPARE(QFile::symLinkTarget(game + QStringLiteral("/token")), QFileInfo(game::tokenStorePath(game)).absoluteFilePath());
    QCOMPARE(readFile(game + QStringLiteral("/Logs/hearthstone.log")), QByteArray("a log line\n"));
    QVERIFY(QFileInfo(game + QStringLiteral("/Cache/empty")).isDir());
    QVERIFY(readFile(game + QStringLiteral("/client.config")).endsWith("Localization.Locale=enUS\nAurora.Port=1119\n"));
    // New inodes in the tree: the changed and added Blizzard files, the
    // files Tavern rewrote (state, client.config) and the token's link,
    // made new in every tree.
    int newInodes = 0;
    for (const QString &path : treeOf(game))
        newInodes += inodes.value(path) != inodeOf(game + u'/' + path) ? 1 : 0;
    QCOMPARE(newInodes, 5 + 2 + 1);
    const auto state = readInstallState(game);
    QCOMPARE((*state)->generation, 2);
    QVERIFY(!QFileInfo::exists(world.side()));
}

void TestInstall::reinstallIsUpToDate()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const ContentTraffic before = world.traffic();
    const quint64 inode = inodeOf(world.game() + QStringLiteral("/Data/OSX/cards0.unity3d"));
    const InstallOutcome again = installGame(world.settings());
    VERIFY_INSTALLED(again);
    QVERIFY(again.report->upToDate);
    QCOMPARE(world.traffic().requests, before.requests);
    QCOMPARE(inodeOf(world.game() + QStringLiteral("/Data/OSX/cards0.unity3d")), inode);
    QVERIFY(!QFileInfo::exists(world.side()));
}

void TestInstall::interruptedFirstInstallLeavesNothing()
{
    const QStringList before{QStringLiteral("staged"),  QStringLiteral("placed"),
                             QStringLiteral("fetched"), QStringLiteral("carried"),
                             QStringLiteral("player-downloaded"), QStringLiteral("player-placed"),
                             QStringLiteral("player"),  QStringLiteral("parts"),
                             QStringLiteral("state-written")};
    const QStringList after{QStringLiteral("exchanged"), QStringLiteral("cleaned")};
    for (const QString &point : before + after) {
        World world;
        InstallSettings settings = world.settings();
        settings.checkpoint = [point](QStringView name) -> Status {
            if (name == point)
                return makeError(ErrorKind::Io, QStringLiteral("injected failure at ") + point);
            return {};
        };
        const Mark start = markOf(world);
        const InstallOutcome failed = installGame(settings);
        QVERIFY2(!failed.ok(), qPrintable(point));
        const QSet<QString> proven = provenOnDisk(world);
        const Mark between = markOf(world);
        if (before.contains(point)) {
            // Nothing that looks installed.
            QVERIFY2(!QFileInfo::exists(world.game()), qPrintable(point));
        } else {
            // Switched in already: complete.
            checkBlizzardFiles(world.game(), world.first);
        }
        const InstallOutcome finished = installGame(world.settings());
        QVERIFY2(finished.ok(), qPrintable(point + QStringLiteral(": ") + finished.error.message));
        checkInstalledBuild(world, world.first);
        VERIFY_NOTHING_BESIDE(world, point);
        checkNoRefetch(world, start, between, proven, neededObjects(world.first), point != QLatin1String("placed"), point);
        QCOMPARE(world.server.hitCount(unityPackagePath()), 1);
    }
}

void TestInstall::interruptedUpdateKeepsThePreviousInstall()
{
    const QStringList before{QStringLiteral("staged"), QStringLiteral("placed"), QStringLiteral("fetched"), QStringLiteral("carried"),
                             QStringLiteral("player"), QStringLiteral("parts"), QStringLiteral("state-written")};
    for (const QString &point : before + QStringList{QStringLiteral("exchanged"), QStringLiteral("cleaned")}) {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        const Mark start = markOf(world);
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        int placed = 0;
        settings.checkpoint = [point, &placed](QStringView name) -> Status {
            // The second object placed, so one is in staging already.
            if (name == point && (name != u"placed" || ++placed == 2))
                return makeError(ErrorKind::Io, QStringLiteral("injected failure at ") + point);
            return {};
        };
        QVERIFY2(!installGame(settings).ok(), qPrintable(point));
        const QSet<QString> proven = provenOnDisk(world);
        const Mark between = markOf(world);
        checkInstalledBuild(world, before.contains(point) ? world.first : world.second);
        const InstallOutcome finished = installGame(world.settings());
        QVERIFY2(finished.ok(), qPrintable(point + QStringLiteral(": ") + finished.error.message));
        checkInstalledBuild(world, world.second);
        checkNoRefetch(world, start, between, proven, neededNewObjects(world.second, world.first), point != QLatin1String("placed"), point);
        QVERIFY2(!QFileInfo::exists(world.side()), qPrintable(point));
    }
}

void TestInstall::killedCommandKeepsAWorkingInstall()
{
    for (const QString &point : {QStringLiteral("placed:2"), QStringLiteral("carried"), QStringLiteral("state-written"),
                                 QStringLiteral("exchanged"), QStringLiteral("cleaned")}) {
        World world;
        CommandRun first = runTavern(cliArguments(world));
        QVERIFY2(first.exitCode == 0, qPrintable(first.err));
        serveBuild(world.server, world.second);
        const Mark start = markOf(world);
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("TAVERN_CRASH_AT"), point);
        const CommandRun killed = runTavern(cliArguments(world), environment);
        QVERIFY2(killed.crashed, qPrintable(point));
        const QSet<QString> proven = provenOnDisk(world);
        const Mark between = markOf(world);
        const bool switched = point == QLatin1String("exchanged") || point == QLatin1String("cleaned");
        checkInstalledBuild(world, switched ? world.second : world.first);
        const CommandRun finished = runTavern(cliArguments(world));
        QVERIFY2(finished.exitCode == 0, qPrintable(point + u' ' + finished.err));
        checkInstalledBuild(world, world.second);
        checkNoRefetch(world, start, between, proven, neededNewObjects(world.second, world.first), !point.startsWith(QLatin1String("placed")),
                       point);
        QVERIFY2(!QFileInfo::exists(world.side()), qPrintable(point));
    }
}

void TestInstall::ctrlCCancelsCleanly()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    // The update's new archive trickles in, so Ctrl+C lands mid-download.
    serveBuild(world.server, world.second);
    for (auto it = world.second.archives.cbegin(); it != world.second.archives.cend(); ++it)
        if (!world.first.archives.contains(it.key())) {
            Script slow{.body = it.value()};
            slow.trickleIntervalMs = 20;
            slow.trickleBytes = 2048;
            world.server.route(it.key(), slow);
        }
    QStringList arguments = cliArguments(world);
    arguments << QStringLiteral("--json");
    const CommandRun cancelled = runTavern(arguments, QProcessEnvironment::systemEnvironment(),
                                           [](const QString &line) { return line.contains(QLatin1String("\"event\":\"progress\"")); });
    QCOMPARE(cancelled.crashed, false);
    QCOMPARE(cancelled.exitCode, 130);
    QVERIFY(cancelled.err.contains(QLatin1String("\"cancelled\":true")));
    checkInstalledBuild(world, world.first);
    // The staged tree is kept for the next run.
    QVERIFY(QFileInfo::exists(world.side() + QStringLiteral("/next/.tavern/staging.json")));
    serveBuild(world.server, world.second);
    const CommandRun finished = runTavern(cliArguments(world));
    QVERIFY2(finished.exitCode == 0, qPrintable(finished.err));
    checkInstalledBuild(world, world.second);
}

namespace {

// Trickles every archive of `build` that `earlier` (if any) lacks, so a
// signal lands while one is in flight.
void trickleArchives(World &world, const SyntheticBuild &build, const SyntheticBuild *earlier = nullptr)
{
    for (auto it = build.archives.cbegin(); it != build.archives.cend(); ++it)
        if (!earlier || !earlier->archives.contains(it.key())) {
            Script slow{.body = it.value()};
            slow.trickleIntervalMs = 20;
            slow.trickleBytes = 2048;
            world.server.route(it.key(), slow);
        }
}

// Every line is one whole JSON object; the objects.
QList<QJsonObject> jsonLines(const QStringList &lines, bool *allWhole)
{
    QList<QJsonObject> objects;
    *allWhole = true;
    for (const QString &line : lines) {
        QJsonParseError error{};
        const QJsonDocument document = QJsonDocument::fromJson(line.toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject())
            *allWhole = false;
        objects.append(document.object());
    }
    return objects;
}

// The signals a process catches and has pending, from /proc/PID/status
// (proc_pid_status(5)): SigCgt, ShdPnd and SigPnd as bit masks.
struct SignalMasks {
    bool read = false;
    quint64 caught = 0;
    quint64 pending = 0;
    QChar state;
};

SignalMasks signalMasks(qint64 pid)
{
    SignalMasks masks;
    QFile status(QStringLiteral("/proc/%1/status").arg(pid));
    if (!status.open(QIODevice::ReadOnly))
        return masks;
    for (const QByteArray &line : status.readAll().split('\n')) {
        const QByteArray value = line.mid(line.indexOf(':') + 1).trimmed();
        if (line.startsWith("SigCgt:"))
            masks.caught = value.toULongLong(nullptr, 16), masks.read = true;
        else if (line.startsWith("ShdPnd:") || line.startsWith("SigPnd:"))
            masks.pending |= value.toULongLong(nullptr, 16);
        else if (line.startsWith("State:"))
            masks.state = QChar::fromLatin1(value.at(0));
    }
    return masks;
}

// A home and XDG directories of the test's own, so the command run never
// reads or writes the real user's settings.
QProcessEnvironment isolated(const World &world)
{
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    const QString home = world.root.filePath(QStringLiteral("home"));
    QDir().mkpath(home);
    environment.insert(QStringLiteral("HOME"), home);
    environment.insert(QStringLiteral("XDG_CONFIG_HOME"), home + QStringLiteral("/.config"));
    environment.insert(QStringLiteral("XDG_DATA_HOME"), home + QStringLiteral("/.local/share"));
    environment.insert(QStringLiteral("XDG_STATE_HOME"), home + QStringLiteral("/.local/state"));
    environment.insert(QStringLiteral("XDG_CACHE_HOME"), home + QStringLiteral("/.cache"));
    return environment;
}

constexpr quint64 bitOf(int signal)
{
    return quint64(1) << (signal - 1);
}

} // namespace

void TestInstall::sigtermStopsAnInstallWithWholeJsonLines()
{
    // SIGTERM (what a service manager or `kill` sends) during an update's
    // download: the same clean stop as Ctrl+C, said to be a stop on
    // request, and with --json every line on both outputs a whole object.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    trickleArchives(world, world.second, &world.first);
    QStringList arguments = cliArguments(world);
    arguments << QStringLiteral("--json");
    const CommandRun stopped = runTavern(arguments, isolated(world),
                                         [](const QString &line) { return line.contains(QLatin1String("\"phase\":\"fetch\"")); }, SIGTERM);
    QCOMPARE(stopped.crashed, false);
    QCOMPARE(stopped.exitCode, 130);
    bool whole = false;
    (void)jsonLines(stopped.out, &whole);
    QVERIFY2(whole, qPrintable(stopped.out.join(u'\n')));
    const QList<QJsonObject> errors = jsonLines(stopped.err.split(u'\n', Qt::SkipEmptyParts), &whole);
    QVERIFY2(whole && errors.size() == 1, qPrintable(stopped.err));
    const QJsonObject error = errors.front();
    QCOMPARE(error.value(QLatin1String("kind")).toString(), QStringLiteral("cancelled"));
    QCOMPARE(error.value(QLatin1String("signal")).toString(), QStringLiteral("SIGTERM"));
    QCOMPARE(error.value(QLatin1String("cancelled")).toBool(), true);
    QVERIFY2(error.value(QLatin1String("error")).toString().startsWith(QLatin1String("stopped on request (SIGTERM); the game directory is as it was")),
             qPrintable(stopped.err));
    // On disk: the previous build whole, the staged one kept for the next run.
    checkInstalledBuild(world, world.first);
    QVERIFY(QFileInfo::exists(world.side() + QStringLiteral("/next/.tavern/staging.json")));
    serveBuild(world.server, world.second);
    const CommandRun finished = runTavern(cliArguments(world), isolated(world));
    QVERIFY2(finished.exitCode == 0, qPrintable(finished.err));
    checkInstalledBuild(world, world.second);
    QVERIFY(!QFileInfo::exists(world.side()));
}

void TestInstall::ctrlCStopsARepairingVerify()
{
    // A verify that found a missing file and downloads it again: Ctrl+C
    // while that download runs stops it; the directory is as it was before
    // the verify, the lock is released, and the next verify repairs it.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString victim = world.game() + QStringLiteral("/Data/OSX/cards0.unity3d");
    QVERIFY(QFile::remove(victim));
    const QStringList before = treeOf(world.game());
    trickleArchives(world, world.first);
    const CommandRun stopped = runTavern(cliArguments(world, QStringLiteral("verify")), isolated(world),
                                         [](const QString &line) { return line.startsWith(QLatin1String("fetch: ")); });
    QCOMPARE(stopped.crashed, false);
    QCOMPARE(stopped.exitCode, 130);
    QVERIFY2(stopped.err.contains(QLatin1String("tavern: stopped on request (Ctrl+C); the game directory is as it was, and the next run "
                                                "continues where this one stopped")),
             qPrintable(stopped.err));
    QCOMPARE(treeOf(world.game()), before);
    QVERIFY(!QFileInfo::exists(victim));
    serveBuild(world.server, world.first);
    const CommandRun repaired = runTavern(cliArguments(world, QStringLiteral("verify")), isolated(world));
    QVERIFY2(repaired.exitCode == 0, qPrintable(repaired.err));
    checkInstalledBuild(world, world.first);
}

void TestInstall::secondSignalEndsTheProcessTheDefaultWay()
{
    // The first SIGINT's delivery puts the default action back
    // (SA_RESETHAND), so a second one, sent while the first is being
    // handled, ends the process as SIGINT does. To send it at that moment
    // for sure, the process is stopped (SIGSTOP) right after the first and
    // /proc shows that the first was delivered: SIGINT no longer caught
    // and no longer pending. Then the second, and SIGCONT. A delivery the
    // stop beat (another thread took SIGSTOP first) is let go and the
    // round tried again.
    World world;
    trickleArchives(world, world.first);
    bool proven = false;
    for (int round = 0; round < 5 && !proven; ++round) {
        QProcess process;
        process.setProcessEnvironment(isolated(world));
        process.setProcessChannelMode(QProcess::SeparateChannels);
        process.start(QStringLiteral(TAVERN_BINARY), cliArguments(world) << QStringLiteral("--json"));
        QVERIFY(process.waitForStarted(10000));
        QByteArray out;
        QElapsedTimer clock;
        clock.start();
        // The test server answers from this thread's event loop.
        while (!out.contains("\"phase\":\"fetch\"") && clock.elapsed() < 30000 && process.state() == QProcess::Running) {
            QTest::qWait(10);
            out += process.readAllStandardOutput();
        }
        QVERIFY2(out.contains("\"phase\":\"fetch\""), out.constData());
        const auto pid = pid_t(process.processId());
        QVERIFY(signalMasks(pid).caught & bitOf(SIGINT));
        ::kill(pid, SIGINT);
        ::kill(pid, SIGSTOP);
        SignalMasks masks;
        for (clock.restart(); clock.elapsed() < 5000; QThread::msleep(1)) {
            masks = signalMasks(pid);
            if (masks.state == u'T' || masks.state == u't')
                break;
        }
        QVERIFY2(masks.read, "no /proc status");
        if (masks.pending & bitOf(SIGINT)) {
            ::kill(pid, SIGCONT);
            QTRY_VERIFY_WITH_TIMEOUT(process.state() == QProcess::NotRunning, 30000);
            QCOMPARE(process.exitCode(), 130);
            qInfo("round %d: the stop came before the first SIGINT was delivered; again", round + 1);
            continue;
        }
        // Delivered (no longer pending): its handler must be gone already.
        const bool stillCaught = masks.caught & bitOf(SIGINT);
        ::kill(pid, stillCaught ? SIGKILL : SIGINT);
        ::kill(pid, SIGCONT);
        QTRY_VERIFY_WITH_TIMEOUT(process.state() == QProcess::NotRunning, 30000);
        QVERIFY2(!stillCaught, "SIGINT is still caught after its first delivery, so a second one would not end the process");
        QCOMPARE(process.exitStatus(), QProcess::CrashExit);
        QCOMPARE(process.exitCode(), SIGINT);
        proven = true;
    }
    QVERIFY2(proven, "the first SIGINT was never delivered before the stop in five rounds");
    // Like SIGKILL: nothing half done, and the next run finishes.
    QVERIFY(!QFileInfo::exists(world.game()) || readInstallState(world.game())->has_value());
    serveBuild(world.server, world.first);
    const CommandRun finished = runTavern(cliArguments(world), isolated(world));
    QVERIFY2(finished.exitCode == 0, qPrintable(finished.err));
    checkInstalledBuild(world, world.first);
}

void TestInstall::ctrlCStopsTheStatusCheck()
{
    // The version check of `status` waits for a patch service that does
    // not answer; Ctrl+C ends it at once, as a stop on request.
    World world;
    world.server.route("/hsb/versions", Script{.body = "x", .headerDelayMs = 60000});
    QProcess process;
    process.setProcessEnvironment(isolated(world));
    process.start(QStringLiteral(TAVERN_BINARY), {QStringLiteral("status"), QStringLiteral("--game-dir"), world.game(),
                                                  QStringLiteral("--patch-url"), world.server.base().toString(), QStringLiteral("--json")});
    QVERIFY(process.waitForStarted(10000));
    QElapsedTimer clock;
    clock.start();
    while (world.server.hitCount("/hsb/versions") == 0 && clock.elapsed() < 10000)
        QTest::qWait(10);
    QCOMPARE(world.server.hitCount("/hsb/versions"), 1);
    ::kill(pid_t(process.processId()), SIGINT);
    clock.restart();
    while (process.state() != QProcess::NotRunning && clock.elapsed() < 10000)
        QTest::qWait(10);
    QCOMPARE(process.state(), QProcess::NotRunning);
    qInfo("status stopped %lld ms after Ctrl+C", clock.elapsed());
    QCOMPARE(process.exitStatus(), QProcess::NormalExit);
    QCOMPARE(process.exitCode(), 130);
    QCOMPARE(process.readAllStandardOutput(), QByteArray());
    const QJsonObject error = QJsonDocument::fromJson(process.readAllStandardError()).object();
    QCOMPARE(error.value(QLatin1String("signal")).toString(), QStringLiteral("SIGINT"));
    QCOMPARE(error.value(QLatin1String("error")).toString(), QStringLiteral("stopped on request (Ctrl+C); nothing was changed"));
}

void TestInstall::cancelTokenStopsTheDownload()
{
    World world;
    for (auto it = world.first.archives.cbegin(); it != world.first.archives.cend(); ++it) {
        Script slow{.body = it.value()};
        slow.trickleIntervalMs = 20;
        slow.trickleBytes = 1024;
        world.server.route(it.key(), slow);
    }
    CancelToken token;
    InstallSettings settings = world.settings();
    settings.cancel = &token;
    QTimer::singleShot(300ms, [&token] { token.cancel(); });
    QElapsedTimer clock;
    clock.start();
    const InstallOutcome outcome = installGame(settings);
    QVERIFY(!outcome.ok());
    QVERIFY(outcome.cancelled);
    QVERIFY(clock.elapsed() < 5000);
    QVERIFY(!QFileInfo::exists(world.game()));
    serveBuild(world.server, world.first);
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.first);
}

void TestInstall::recoveryRolls()
{
    // An interruption between the two renames of the fallback switch: the
    // game directory is missing and the old tree is in previous/.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.withoutExchange = true;
    settings.checkpoint = [](QStringView name) -> Status {
        return name == u"between-renames" ? Status(makeError(ErrorKind::Io, QStringLiteral("stop between the renames"))) : Status{};
    };
    QVERIFY(!installGame(settings).ok());
    QVERIFY(!QFileInfo::exists(world.game()));
    QVERIFY(QFileInfo::exists(world.side() + QStringLiteral("/previous/.tavern/install.json")));
    settings.checkpoint = {};
    settings.dryRun = true;
    // A dry run writes nothing and recovers nothing.
    VERIFY_INSTALLED(installGame(settings));
    QVERIFY(!QFileInfo::exists(world.game()));
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);

    // A switch whose cleanup was interrupted: staging.json in the live tree
    // and the old tree still in next/.
    serveBuild(world.server, world.first);
    settings = world.settings();
    settings.checkpoint = [](QStringView name) -> Status {
        return name == u"exchanged" ? Status(makeError(ErrorKind::Io, QStringLiteral("stop after the switch"))) : Status{};
    };
    QVERIFY(!installGame(settings).ok());
    QVERIFY(QFileInfo::exists(world.game() + QStringLiteral("/.tavern/staging.json")));
    QVERIFY(QFileInfo::exists(world.side() + QStringLiteral("/next/.tavern/install.json")));
    VERIFY_INSTALLED(installGame(world.settings()));
    QVERIFY(!QFileInfo::exists(world.game() + QStringLiteral("/.tavern/staging.json")));
    QVERIFY(!QFileInfo::exists(world.side()));
    checkInstalledBuild(world, world.first);
}

void TestInstall::fallbackSwitchRollsBack()
{
    // Without RENAME_EXCHANGE the switch is two renames; stopped between
    // them, the game directory is missing for a moment, and the next run
    // puts the previous install back first, then finishes the update.
    World world;
    InstallSettings settings = world.settings();
    settings.withoutExchange = true;
    VERIFY_INSTALLED(installGame(settings));
    serveBuild(world.server, world.second);
    settings.checkpoint = [](QStringView name) -> Status {
        if (name == u"between-renames")
            return makeError(ErrorKind::Io, QStringLiteral("injected failure between the renames"));
        return {};
    };
    QVERIFY(!installGame(settings).ok());
    QVERIFY(!QFileInfo::exists(world.game()));
    QVERIFY(QFileInfo::exists(world.side() + QStringLiteral("/previous/.tavern/install.json")));
    settings.checkpoint = {};
    settings.dryRun = true;
    VERIFY_INSTALLED(installGame(settings));
    settings.dryRun = false;
    settings.only = {QStringLiteral("nothing/")};
    // A run for another selection still recovers first: the previous
    // install is back before anything else happens.
    const InstallOutcome other = installGame(settings);
    VERIFY_INSTALLED(other);
    QCOMPARE(other.report->files, 0);
    settings.only.clear();
    VERIFY_INSTALLED(installGame(settings));
    checkInstalledBuild(world, world.second);
    QVERIFY(!QFileInfo::exists(world.side()));
}

void TestInstall::onlyAndDryRun()
{
    World world;
    InstallSettings settings = world.settings();
    settings.only = {QStringLiteral("Strings/"), QStringLiteral("Data/OSX/cards1")};
    settings.dryRun = true;
    InstallOutcome outcome = installGame(settings);
    VERIFY_INSTALLED(outcome);
    QCOMPARE(outcome.report->files, 2);
    QCOMPARE(outcome.report->planFiles, contentFilesOf(world.first));
    QVERIFY(!QFileInfo::exists(world.game()));
    settings.dryRun = false;
    outcome = installGame(settings);
    VERIFY_INSTALLED(outcome);
    QVERIFY(outcome.report->partsSkipped);
    QCOMPARE(treeOf(world.game()), (QStringList{QStringLiteral(".tavern/install.json"), QStringLiteral("Data/OSX/cards1.unity3d"),
                                                QStringLiteral("Strings/enUS/GLOBAL.txt")}));
    VerifySettings verify;
    verify.install = world.settings();
    const VerifyOutcome checked = verifyGame(verify);
    QVERIFY(checked.ok());
    QCOMPARE(checked.report->checked, 2);
    QVERIFY(checked.report->problems.isEmpty());
}

void TestInstall::jsonProgressLines()
{
    World world;
    QStringList arguments = cliArguments(world);
    arguments << QStringLiteral("--json");
    const CommandRun run = runTavern(arguments);
    QCOMPARE(run.exitCode, 0);
    QVERIFY(!run.out.isEmpty());
    QSet<QString> events;
    QJsonObject last;
    bool sawProgress = false;
    for (const QString &line : run.out) {
        QJsonParseError error{};
        const QJsonObject object = QJsonDocument::fromJson(line.toUtf8(), &error).object();
        QVERIFY2(error.error == QJsonParseError::NoError, qPrintable(line));
        events.insert(object.value(QLatin1String("event")).toString());
        if (object.value(QLatin1String("event")) == QLatin1String("progress") && object.value(QLatin1String("phase")) == QLatin1String("fetch")) {
            sawProgress = true;
            for (const char *field : {"files", "filesTotal", "bytes", "bytesTotal", "bytesReceived", "bytesPerSecond"})
                QVERIFY2(object.contains(QLatin1String(field)), field);
        }
        last = object;
    }
    QVERIFY(sawProgress);
    QCOMPARE(last.value(QLatin1String("event")).toString(), QStringLiteral("result"));
    QCOMPARE(last.value(QLatin1String("version")).toString(), QStringLiteral("1.0.0.100"));
    QVERIFY(events.contains(QStringLiteral("phase")));
    const CommandRun verify = runTavern(cliArguments(world, QStringLiteral("verify")) << QStringLiteral("--json"));
    QCOMPARE(verify.exitCode, 0);
    const QJsonObject result = QJsonDocument::fromJson(verify.out.last().toUtf8()).object();
    QCOMPARE(result.value(QLatin1String("problems")).toArray().size(), 0);
    QCOMPARE(result.value(QLatin1String("fast")).toInt(), result.value(QLatin1String("checked")).toInt());

    // A check reports its progress in the same style, phase
    // "check" (files by size and time) and phase "hash" (files and bytes
    // read), each ending at its total: --deep, and a repairing verify that
    // reads a changed file and then downloads it again.
    const auto checkProgress = [](const CommandRun &run, const QString &phase) {
        bool whole = false;
        QList<QJsonObject> found;
        for (const QJsonObject &object : jsonLines(run.out, &whole))
            if (object.value(QLatin1String("event")) == QLatin1String("progress") && object.value(QLatin1String("phase")) == phase) {
                for (const char *field : {"files", "filesTotal", "bytes", "bytesTotal", "bytesReceived", "bytesPerSecond"})
                    if (!object.contains(QLatin1String(field)))
                        return QList<QJsonObject>{};
                found.append(object);
            }
        return whole ? found : QList<QJsonObject>{};
    };
    const CommandRun deep = runTavern(cliArguments(world, QStringLiteral("verify")) << QStringLiteral("--deep") << QStringLiteral("--json"));
    QCOMPARE(deep.exitCode, 0);
    for (const QString &phase : {QStringLiteral("check"), QStringLiteral("hash")}) {
        const QList<QJsonObject> ticks = checkProgress(deep, phase);
        QVERIFY2(!ticks.isEmpty(), qPrintable(phase));
        QCOMPARE(ticks.last().value(QLatin1String("files")).toInt(), ticks.last().value(QLatin1String("filesTotal")).toInt());
        QCOMPARE(ticks.last().value(QLatin1String("bytes")).toDouble(), ticks.last().value(QLatin1String("bytesTotal")).toDouble());
    }
    const QString damaged = world.game() + QStringLiteral("/Data/OSX/cards0.unity3d");
    QByteArray bytes = readFile(damaged);
    bytes[10] = char(bytes[10] ^ 0x55);
    QVERIFY(QFile::remove(damaged));
    QVERIFY(writeFile(damaged, bytes));
    const CommandRun repair = runTavern(cliArguments(world, QStringLiteral("verify")) << QStringLiteral("--json"));
    QCOMPARE(repair.exitCode, 0);
    const QList<QJsonObject> read = checkProgress(repair, QStringLiteral("hash"));
    QVERIFY(!read.isEmpty());
    QCOMPARE(read.last().value(QLatin1String("files")).toInt(), 1);
    QVERIFY(!checkProgress(repair, QStringLiteral("check")).isEmpty());
    QVERIFY(QJsonDocument::fromJson(repair.out.last().toUtf8()).object().contains(QLatin1String("repair")));
    checkInstalledBuild(world, world.first);
}

void TestInstall::ensurePlayerCanBeCancelled()
{
    World world;
    Script slow{200, world.package};
    slow.trickleIntervalMs = 30;
    slow.trickleBytes = 256;
    world.server.route(unityPackagePath(), slow);
    QTemporaryDir game, cache;
    QVERIFY(writeGameVersion(game.path(), unityVersion));
    CancelToken token;
    unity::EnsureOptions options = world.settings().unity;
    options.cancel = &token;
    qint64 lastDone = -1, lastTotal = 0;
    options.progress = [&](qint64 done, qint64 total) {
        lastDone = done;
        lastTotal = total;
    };
    QTimer::singleShot(300ms, [&token] { token.cancel(); });
    QElapsedTimer clock;
    clock.start();
    const unity::EnsureOutcome outcome = unity::ensurePlayer(game.path(), cache.path(), options);
    QVERIFY(!outcome.ok());
    QCOMPARE(outcome.network, net::NetError::Cancelled);
    QVERIFY(clock.elapsed() < 5000);
    QVERIFY(lastDone > 0 && lastDone < world.package.size());
    QCOMPARE(lastTotal, world.package.size());
    QVERIFY(!QFileInfo::exists(game.filePath(QLatin1String(unity::playerMarkerName))));
    // Not cancelled, it completes (resuming the part already downloaded).
    world.server.route(unityPackagePath(), Script{200, world.package});
    unity::EnsureOptions plain = world.settings().unity;
    const unity::EnsureOutcome done = unity::ensurePlayer(game.path(), cache.path(), plain);
    QVERIFY2(done.ok(), qPrintable(done.error.message));
}

void TestInstall::verifyRepairsStandInsAndTheBlockWithoutDownloads()
{
    // The stand-ins, their record and Mono's config with its dllmap block are
    // managed files: tavern verify finds each one damaged and its repair puts
    // it back from the built stand-ins, without asking the network for the
    // game or the Unity package (the player counts as intact without the
    // block, src/unity/monoconfig.h).
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString game = world.game();
    const QString config = game + u'/' + QLatin1String(unity::monoConfigTarget);
    const QString standIn = game + QStringLiteral("/Bin/Hearthstone_Data/Plugins/libSecurity.so");
    const QString record = game + u'/' + QLatin1String(launch::standInMarkerName);
    const QByteArray configBefore = readFile(config);
    const QByteArray recordBefore = readFile(record);
    QVERIFY(configBefore.contains(unity::dllmapBegin));

    QVERIFY(QFile::remove(standIn));
    QVERIFY(QFile::remove(record));
    QVERIFY(writeFile(config, unity::withoutDllmapBlock(configBefore).value()));
    // The launch check sees it too.
    const launch::PreflightReport broken = launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest);
    QVERIFY(!broken.launchable());
    QCOMPARE(launch::nameOf(broken.problems.front().kind), QStringLiteral("stand-in-missing"));

    const ContentTraffic before = world.traffic();
    const int packageHits = world.server.hitCount(unityPackagePath());
    const int apiHits = world.server.hitCount(unityApiPath());
    VerifySettings settings;
    settings.install = world.settings();
    settings.repair = false;
    VerifyOutcome outcome = verifyGame(settings);
    QVERIFY(outcome.ok());
    QStringList found;
    for (const FileProblem &problem : outcome.report->problems)
        found << nameOf(problem.origin) + u':' + problem.kind;
    found.sort();
    QCOMPARE(found, (QStringList{QStringLiteral("mono-config:size"), QStringLiteral("stand-in-record:missing"), QStringLiteral("stand-in:missing")}));

    settings.repair = true;
    outcome = verifyGame(settings);
    QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
    QVERIFY(outcome.report->repair);
    QCOMPARE(outcome.report->repair->unityAction, QStringLiteral("already-installed"));
    QCOMPARE(outcome.report->repair->fetchObjects, 0);
    QCOMPARE(readFile(config), configBefore);
    QCOMPARE(readFile(record), recordBefore);
    QCOMPARE(readFile(standIn), readFile(standInsDir() + QStringLiteral("/lib/libSecurity.so")));
    QCOMPARE(world.traffic().requests, before.requests);
    QCOMPARE(world.server.hitCount(unityPackagePath()), packageHits);
    QCOMPARE(world.server.hitCount(unityApiPath()), apiHits);
    checkInstalledBuild(world, world.first);
    QVERIFY(launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest).launchable());
    // The player's marker and the block keep agreeing: ensurePlayer finds
    // the player intact with the block in place.
    const auto marker = unity::readPlayerMarker(game);
    QVERIFY(marker.ok());
    QVERIFY(unity::checkInstalledPlayer(game, *marker).ok());
}

// The game's update of Assembly-CSharp.dll to `imports`, as build `id`.
SyntheticBuild buildImporting(World &world, const QList<SyntheticImport> &imports, int id)
{
    QList<SyntheticFile> files = secondFiles();
    for (SyntheticFile &file : files)
        if (file.path == "Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll")
            file.content = managedAssembly(imports, 1000 + id);
    return makeBuild(files, QStringLiteral("1.0.1.%1").arg(id), id, &world.first);
}

void TestInstall::addedImportsGetDefaultAnswers()
{
    // An update whose DLL imports functions the built stand-ins lack: each
    // whose return the default answer serves gets it through its own
    // dllmap entry; a struct returned by value is named and left; the
    // update goes through and the game is launchable.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QByteArray module = covered().module;
    const QByteArray framework = "/System/Library/Frameworks/TavernNew.framework/TavernNew";
    const QList<SyntheticImport> added{covered(),
                                       {module, "TavernNewInteger", 0x08},
                                       {module, "TavernNewPointer", 0x0E},
                                       {module, "TavernNewVoid", 0x01},
                                       {module, "TavernNewFloat", 0x0D},
                                       {module, "TavernNewEnum", 0x11},
                                       {module, "TavernNewStruct", 0x11, true},
                                       {framework, "TavernFrameworkCall", 0x18}};
    // The reader tells the returns apart from the method signatures.
    const auto read = launch::readNativeImports(managedAssembly(added));
    VERIFY_OK(read);
    QStringList shapes;
    for (const launch::NativeImport &import : *read)
        shapes.append(launch::nameOf(import.returns));
    QCOMPARE(shapes, (QStringList{QStringLiteral("integer"), QStringLiteral("integer"), QStringLiteral("pointer"), QStringLiteral("void"),
                                  QStringLiteral("float"), QStringLiteral("integer"), QStringLiteral("struct"), QStringLiteral("integer")}));
    // covered() is the first function of its library, whose return the
    // manifest does not give; the test only needs it to stay exported.

    serveBuild(world.server, buildImporting(world, added, 102));
    const InstallOutcome outcome = installGame(world.settings());
    VERIFY_INSTALLED(outcome);
    const QString game = world.game();
    const auto marker = launch::readStandInMarker(game);
    QVERIFY(marker.ok());
    QStringList answered;
    for (const launch::DefaultAnswer &answer : marker->defaults)
        answered.append(answer.function + u'=' + answer.returns + u'=' + answer.answer);
    // Sorted by module, then function: the framework's path sorts first
    // unless the stand-in's module does.
    const bool frameworkFirst = QString::fromUtf8(framework) < QString::fromUtf8(module);
    QStringList expected{QStringLiteral("TavernNewEnum=integer"), QStringLiteral("TavernNewFloat=float"), QStringLiteral("TavernNewInteger=integer"),
                         QStringLiteral("TavernNewPointer=pointer"), QStringLiteral("TavernNewVoid=void")};
    if (frameworkFirst)
        expected.prepend(QStringLiteral("TavernFrameworkCall=integer"));
    else
        expected.append(QStringLiteral("TavernFrameworkCall=integer"));
    for (int i = 0; i < expected.size(); ++i)
        expected[i] += QStringLiteral("=tavern_default_%1").arg(i);
    QCOMPARE(answered, expected);
    QCOMPARE(int(marker->unanswered.size()), 1);
    QCOMPARE(marker->unanswered.front().function, QStringLiteral("TavernNewStruct"));
    QCOMPARE(marker->unanswered.front().reason, QStringLiteral("returns a struct by value"));
    // The block: the function entries first, then the library lines.
    const QString configPath = game + u'/' + QLatin1String(unity::monoConfigTarget);
    const QByteArray config = readFile(configPath);
    const auto lines = unity::dllmapBlockLines(config);
    QVERIFY(lines.has_value());
    QCOMPARE(*lines, marker->dllmapLines);
    for (int i = 0; i < lines->size(); ++i)
        QCOMPARE(lines->at(i).contains(QLatin1String("<dllentry")), i < expected.size());
    QVERIFY(config.contains("name=\"TavernNewFloat\""));
    QVERIFY(!config.contains("TavernNewStruct"));
    QVERIFY(QFileInfo::exists(game + QStringLiteral("/Bin/Hearthstone_Data/Plugins/libtavern-defaults.so")));
    // The launch check and verify accept it; the player is still the package's.
    const launch::PreflightReport preflight = launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest);
    QVERIFY2(preflight.launchable(), preflight.launchable() ? "" : qPrintable(preflight.problems.front().message));
    const auto player = unity::readPlayerMarker(game);
    QVERIFY(player.ok());
    QVERIFY(unity::checkInstalledPlayer(game, *player).ok());

    // A repeated install changes nothing.
    const QByteArray recordBefore = readFile(game + u'/' + QLatin1String(launch::standInMarkerName));
    const InstallOutcome again = installGame(world.settings());
    VERIFY_INSTALLED(again);
    QVERIFY(again.report->upToDate);
    QCOMPARE(readFile(configPath), config);
    QCOMPARE(readFile(game + u'/' + QLatin1String(launch::standInMarkerName)), recordBefore);

    // The game changes behind Tavern's back (a new import the record does
    // not know): the launch check calls it damage, which a repair mends.
    const QString dll = game + QStringLiteral("/Bin/Hearthstone_Data/Managed/Assembly-CSharp.dll");
    const QByteArray installedDll = readFile(dll);
    QList<SyntheticImport> more = added;
    more.append({module, "TavernBehindTheBack", 0x08});
    QVERIFY(QFile::remove(dll));
    QVERIFY(writeFile(dll, managedAssembly(more, 1102)));
    const launch::PreflightReport changed = launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest);
    QVERIFY(!changed.launchable());
    QCOMPARE(changed.problems.front().kind, launch::LaunchError::StandInChanged);
    QVERIFY2(changed.problems.front().message.contains(QStringLiteral("TavernBehindTheBack")), qPrintable(changed.problems.front().message));
    QVERIFY(QFile::remove(dll));
    QVERIFY(writeFile(dll, installedDll));
    QVERIFY(launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest).launchable());

    // An update that removes the added imports again: no entry is left.
    serveBuild(world.server, buildImporting(world, {covered()}, 103));
    VERIFY_INSTALLED(installGame(world.settings()));
    const auto plain = launch::readStandInMarker(game);
    QVERIFY(plain.ok());
    QVERIFY(plain->defaults.empty() && plain->unanswered.empty());
    const QByteArray restored = readFile(configPath);
    QVERIFY(!restored.contains("dllentry"));
    // And the block, entries and all, comes out byte for byte: the config
    // without it is the package's (the player marker's MD5).
    QVERIFY(!unity::withoutDllmapBlock(config).value().contains("tavern"));
    QCOMPARE(md5Of(unity::withoutDllmapBlock(config).value()), md5Of(unity::withoutDllmapBlock(restored).value()));
    QVERIFY(launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest).launchable());
}

void TestInstall::standInsWithoutDefaultsAreRefused()
{
    // A set built before the defaults library existed cannot answer an
    // added import: refused before the switch, with its kind, a plain
    // message for the window and the developer's way out for the command
    // line apart from it; the previous install stays.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    QTemporaryDir copy;
    QProcess cp;
    cp.start(QStringLiteral("cp"), {QStringLiteral("-a"), standInsDir() + QStringLiteral("/."), copy.path()});
    QVERIFY(cp.waitForFinished(10000) && cp.exitCode() == 0);
    const QString manifestPath = copy.filePath(QStringLiteral("manifest.json"));
    QJsonObject manifest = QJsonDocument::fromJson(readFile(manifestPath)).object();
    QVERIFY(manifest.contains(QStringLiteral("defaults")));
    manifest.remove(QStringLiteral("defaults"));
    QVERIFY(writeFile(manifestPath, QJsonDocument(manifest).toJson()));
    serveBuild(world.server, buildImporting(world, {covered(), {covered().module, "TavernNoSuchFunction"}}, 102));
    InstallSettings settings = world.settings();
    settings.standInsDir = copy.path();
    const InstallOutcome outcome = installGame(settings);
    QVERIFY(!outcome.ok());
    QCOMPARE(outcome.errorKind, QStringLiteral("stand-ins-outdated"));
    QVERIFY2(outcome.error.message.contains(QStringLiteral("TavernNoSuchFunction")), qPrintable(outcome.error.message));
    QVERIFY2(!outcome.error.message.contains(QStringLiteral("stubs/build")), qPrintable(outcome.error.message));
    QVERIFY2(outcome.action.contains(QStringLiteral("stubs/build")), qPrintable(outcome.action));
    checkInstalledBuild(world, world.first);
}

void TestInstall::newStandInsMakeATransaction()
{
    // stubs/build after a game update gives new stand-ins: the next install
    // puts them in although no game file changed.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    QTemporaryDir copy;
    QProcess cp;
    cp.start(QStringLiteral("cp"), {QStringLiteral("-a"), standInsDir() + QStringLiteral("/."), copy.path()});
    QVERIFY(cp.waitForFinished(10000) && cp.exitCode() == 0);
    const QString library = copy.filePath(QStringLiteral("lib/libSecurity.so"));
    QByteArray bytes = readFile(library);
    bytes.append(QByteArray(16, '\0')); // trailing bytes: still the same ELF exports
    QVERIFY(writeFile(library, bytes));
    InstallSettings settings = world.settings();
    settings.standInsDir = copy.path();
    const InstallOutcome outcome = installGame(settings);
    VERIFY_INSTALLED(outcome);
    QVERIFY(!outcome.report->upToDate);
    QCOMPARE(outcome.report->fetchObjects, 0);
    QCOMPARE(readFile(world.game() + QStringLiteral("/Bin/Hearthstone_Data/Plugins/libSecurity.so")), bytes);
    // And then it is up to date.
    const InstallOutcome again = installGame(settings);
    VERIFY_INSTALLED(again);
    QVERIFY(again.report->upToDate);
}

void TestInstall::theLockKeepsInstallsAwayFromTheGame()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    {
        // The game runs from the directory (what tavern launch holds).
        auto playing = launch::InstallLock::acquire(world.game(), launch::LockPurpose::Play, QStringLiteral("tavern launch"));
        QVERIFY(playing.ok());
        serveBuild(world.server, world.second);
        const InstallOutcome update = installGame(world.settings());
        QVERIFY(!update.ok());
        QCOMPARE(update.errorKind, QStringLiteral("game-running"));
        QVERIFY2(update.error.message.contains(QStringLiteral("tavern launch")), qPrintable(update.error.message));
        VerifySettings verify;
        verify.install = world.settings();
        const VerifyOutcome repair = verifyGame(verify);
        QVERIFY(!repair.ok());
        QCOMPARE(repair.errorKind, QStringLiteral("game-running"));
        // A check alone needs no lock.
        verify.repair = false;
        QVERIFY(verifyGame(verify).ok());
        // The command says the same, with the kind in its JSON error.
        QProcess tavern;
        tavern.start(QStringLiteral(TAVERN_BINARY), cliArguments(world) << QStringLiteral("--json"));
        QVERIFY(tavern.waitForFinished(30000));
        QCOMPARE(tavern.exitCode(), 1);
        const QJsonObject error = QJsonDocument::fromJson(tavern.readAllStandardError().trimmed()).object();
        QCOMPARE(error.value(QStringLiteral("kind")).toString(), QStringLiteral("game-running"));
        checkInstalledBuild(world, world.first);
    }
    // The game ended: the update goes ahead.
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    QVERIFY(!QFileInfo::exists(world.side()));
}

void TestInstall::killedInThePlayerPhaseLeavesNothingOnceFinished()
{
    // The kill test's case (seed 2664701821, round 3): a first install
    // killed in the player phase, finished by the next run, then updated.
    // Killed at player-placed, the package is still complete in the cache
    // and the player with its marker is in the staged tree, so the next run
    // finds the player installed and downloads nothing.
    for (const QString &point : {QStringLiteral("player-downloaded"), QStringLiteral("player-placed"), QStringLiteral("player")}) {
        World world;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("TAVERN_CRASH_AT"), point);
        const CommandRun killed = runTavern(cliArguments(world), environment);
        QVERIFY2(killed.crashed, qPrintable(point));
        QVERIFY2(!QFileInfo::exists(world.game()), qPrintable(point));
        const bool packageLeft = QFileInfo::exists(world.side() + QStringLiteral("/cache/unity-player/") + QLatin1String(unityVersion));
        QVERIFY2(packageLeft == (point != QLatin1String("player")), qPrintable(point + QStringLiteral(": ") + besideTheGame(world).join(u' ')));
        const CommandRun finished = runTavern(cliArguments(world));
        QVERIFY2(finished.exitCode == 0, qPrintable(point + u' ' + finished.err));
        checkInstalledBuild(world, world.first);
        VERIFY_NOTHING_BESIDE(world, point + QStringLiteral(" (first install)"));
        QCOMPARE(world.server.hitCount(unityPackagePath()), 1);
        serveBuild(world.server, world.second);
        const CommandRun updated = runTavern(cliArguments(world));
        QVERIFY2(updated.exitCode == 0, qPrintable(point + u' ' + updated.err));
        checkInstalledBuild(world, world.second);
        VERIFY_NOTHING_BESIDE(world, point + QStringLiteral(" (update)"));
    }
}

void TestInstall::finishedRunsClearWhatEarlierRunsLeft()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString packageDir = world.side() + QStringLiteral("/cache/unity-player/") + QLatin1String(unityVersion);
    // What an earlier run of transaction `transaction` left beside the
    // game: its record first, as the installer writes it, and the record
    // in the cache the installer made for that install (the cache is the
    // install's only with it).
    const QString cacheRecord = world.side() + QStringLiteral("/cache/install-id");
    const QString installId = readInstallState(world.game())->value().installId;
    QVERIFY(!installId.isEmpty());
    const QByteArray cacheRecordBytes = installId.toUtf8() + '\n';
    const auto recordOf = [&world, &installId](const QString &transaction) {
        struct stat status{};
        QVERIFY(::stat(QFile::encodeName(world.game()).constData(), &status) == 0);
        const QJsonObject record{{QStringLiteral("format"), 1},
                                 {QStringLiteral("kind"), QStringLiteral("tavern-transaction")},
                                 {QStringLiteral("game"), QStringLiteral("hs")},
                                 {QStringLiteral("installId"), installId},
                                 {QStringLiteral("transaction"), transaction},
                                 {QStringLiteral("replaces"), QJsonObject{{QStringLiteral("device"), QString::number(status.st_dev)},
                                                                          {QStringLiteral("inode"), QString::number(status.st_ino)}}}};
        QVERIFY(writeFile(world.side() + QStringLiteral("/transaction.json"), QJsonDocument(record).toJson()));
    };
    recordOf(QStringLiteral("x"));

    // Already up to date, with a package an earlier run left in the cache
    // (complete and partial).
    QVERIFY(writeFile(packageDir + QStringLiteral("/player.pkg"), world.package));
    QVERIFY(writeFile(packageDir + QStringLiteral("/other.pkg.part"), world.package.left(100)));
    QVERIFY(writeFile(cacheRecord, cacheRecordBytes));
    InstallOutcome again = installGame(world.settings());
    VERIFY_INSTALLED(again);
    QVERIFY(again.report->upToDate);
    VERIFY_NOTHING_BESIDE(world, "up to date, stale cache");

    // Already up to date, with the staged tree of an interrupted install of
    // another build: the directory is complete, nothing needs it.
    recordOf(QStringLiteral("x"));
    QVERIFY(writeFile(world.side() + QStringLiteral("/next/.tavern/staging.json"),
                      R"({"buildConfig": "00000000000000000000000000000000", "region": "eu", "locale": "enUS", "only": [], "transaction": "x"})"));
    QVERIFY(writeFile(world.side() + QStringLiteral("/next/Data/OSX/staged.unity3d"), "staged"));
    again = installGame(world.settings());
    VERIFY_INSTALLED(again);
    QVERIFY(again.report->upToDate);
    VERIFY_NOTHING_BESIDE(world, "up to date, stale staged tree");

    // A run killed while it deleted the replaced tree after the switch: the
    // marker in the game directory is gone, half of the old tree is left
    // under the name the deletion gave it.
    recordOf(QStringLiteral("x"));
    QVERIFY(writeFile(world.side() + QStringLiteral("/discard-x/Data/OSX/old.unity3d"), "old tree"));
    QVERIFY(writeFile(world.side() + QStringLiteral("/discard-x/.tavern/install.json"), "{}"));
    VERIFY_INSTALLED(installGame(world.settings()));
    VERIFY_NOTHING_BESIDE(world, "half-deleted old tree");

    // A repair (tavern verify), with a stale cache, which holds the lock for
    // the whole run and releases it after the repair's cleanup.
    recordOf(QStringLiteral("y"));
    QVERIFY(writeFile(packageDir + QStringLiteral("/player.pkg"), world.package));
    QVERIFY(writeFile(cacheRecord, cacheRecordBytes));
    QVERIFY(writeFile(world.game() + QStringLiteral("/Data/OSX/cards0.unity3d"), "damaged"));
    VerifySettings verify;
    verify.install = world.settings();
    const VerifyOutcome repaired = verifyGame(verify);
    QVERIFY2(repaired.ok(), qPrintable(repaired.error.message));
    QVERIFY(repaired.report->repair.has_value());
    checkInstalledBuild(world, world.first);
    VERIFY_NOTHING_BESIDE(world, "repair");

    // An update with a stale package of another Unity version in the cache.
    recordOf(QStringLiteral("z"));
    QVERIFY(writeFile(world.side() + QStringLiteral("/cache/unity-player/2022.3.1f1/old.pkg.part"), "old"));
    QVERIFY(writeFile(cacheRecord, cacheRecordBytes));
    serveBuild(world.server, world.second);
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    VERIFY_NOTHING_BESIDE(world, "update");
}

void TestInstall::aGameLeftRunningKeepsTheInstallOut()
{
    // The window's "close Tavern when the game starts": the lock is left
    // with the game's process in it (InstallLock::leaveForGame), and an
    // update must wait for that game without touching the side directory.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    QProcess game;
    game.start(QStringLiteral("sleep"), {QStringLiteral("60")});
    QVERIFY(game.waitForStarted());
    {
        auto playing = launch::InstallLock::acquire(world.game(), launch::LockPurpose::Play, QStringLiteral("tavern (window)"));
        QVERIFY(playing.ok());
        QVERIFY(playing->setGameProcess(game.processId()).ok());
        playing->leaveForGame();
    }
    const QStringList leftForGame{QStringLiteral(".hs.tavern/"), QStringLiteral(".hs.tavern/lock (%1 bytes)").arg(QFileInfo(launch::lockPathOf(world.game())).size())};
    QCOMPARE(besideTheGame(world), leftForGame);
    serveBuild(world.server, world.second);
    const InstallOutcome refused = installGame(world.settings());
    QVERIFY(!refused.ok());
    QCOMPARE(refused.errorKind, QStringLiteral("game-running"));
    const CommandRun command = runTavern(cliArguments(world));
    QCOMPARE(command.exitCode, 1);
    VerifySettings verify;
    verify.install = world.settings();
    QCOMPARE(verifyGame(verify).errorKind, QStringLiteral("game-running"));
    // Nothing was staged or removed: the lock record still names the game.
    QCOMPARE(besideTheGame(world), leftForGame);
    checkInstalledBuild(world, world.first);
    game.kill();
    QVERIFY(game.waitForFinished());
    const InstallOutcome updated = installGame(world.settings());
    VERIFY_INSTALLED(updated);
    checkInstalledBuild(world, world.second);
    VERIFY_NOTHING_BESIDE(world, "after the game ended");
}

namespace {

// Every entry under `directory` with its type, mode, size, time, link
// target and bytes, so a comparison shows any change at all.
QStringList snapshotOf(const QString &directory)
{
    QStringList lines;
    QDirIterator it(directory, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        struct stat status{};
        ::lstat(QFile::encodeName(info.filePath()).constData(), &status);
        QString line = QStringLiteral("%1 %2 %3 %4.%5").arg(info.filePath()).arg(status.st_mode, 0, 8).arg(status.st_size)
                           .arg(status.st_mtim.tv_sec).arg(status.st_mtim.tv_nsec);
        if (S_ISREG(status.st_mode))
            line += u' ' + md5Hex(readFile(info.filePath()));
        if (S_ISLNK(status.st_mode))
            line += QStringLiteral(" -> ") + info.symLinkTarget();
        lines.append(line);
    }
    lines.sort();
    return lines;
}

} // namespace

void TestInstall::aDryRunWritesNothing()
{
    // Draft 45: nothing at all, also in the store, on a first run and with
    // an existing store and install.
    World world;
    InstallSettings settings = world.settings();
    settings.dryRun = true;
    VERIFY_INSTALLED(installGame(settings));
    QVERIFY2(!QFileInfo::exists(world.store()), "a dry run created the store");
    QVERIFY(!QFileInfo::exists(world.game()));
    QVERIFY(!QFileInfo::exists(world.side()));
    const CommandRun dry = runTavern(cliArguments(world) << QStringLiteral("--dry-run"));
    QCOMPARE(dry.exitCode, 0);
    QVERIFY2(!QFileInfo::exists(world.store()), "tavern install --dry-run created the store");

    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    const QStringList before = snapshotOf(world.root.path());
    const InstallOutcome planned = installGame(settings);
    VERIFY_INSTALLED(planned);
    QCOMPARE(planned.report->version, world.second.versionsName);
    QCOMPARE(snapshotOf(world.root.path()), before);
    QCOMPARE(runTavern(cliArguments(world) << QStringLiteral("--dry-run")).exitCode, 0);
    QCOMPARE(snapshotOf(world.root.path()), before);
    // verify --no-repair of a directory without a state plans the current
    // build; that too only reads.
    QVERIFY(QFile::remove(world.game() + QStringLiteral("/.tavern/install.json")));
    const QStringList unstated = snapshotOf(world.root.path());
    VerifySettings check;
    check.install = world.settings();
    check.repair = false;
    QVERIFY(verifyGame(check).ok());
    QCOMPARE(snapshotOf(world.root.path()), unstated);
}

void TestInstall::recoveryLeavesForeignTreesAlone()
{
    // Draft 35: directories that only carry the names of Tavern's work, made
    // by someone else, are neither deleted nor moved into place.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    QVERIFY(writeFile(world.side() + QStringLiteral("/next/my-notes.txt"), "notes of mine"));
    QVERIFY(writeFile(world.side() + QStringLiteral("/previous/photo.jpg"), randomBytes(4000, 77)));
    const QStringList side = snapshotOf(world.side());
    const QStringList game = snapshotOf(world.game());
    const InstallOutcome refused = installGame(world.settings());
    QVERIFY2(!refused.ok(), "the install went ahead over trees it did not make");
    QVERIFY2(refused.error.message.contains(QLatin1String("next")), qPrintable(refused.error.message));
    QCOMPARE(snapshotOf(world.side()), side);
    QCOMPARE(snapshotOf(world.game()), game);
    // verify finds the install sound and so has no reason to touch them.
    VerifySettings verify;
    verify.install = world.settings();
    QVERIFY(verifyGame(verify).ok());
    QCOMPARE(snapshotOf(world.side()), side);

    // No game directory and a "previous" tree: it is not moved into place.
    const QString away = world.root.filePath(QStringLiteral("away"));
    QVERIFY(QDir().rename(world.game(), away));
    QVERIFY(QDir(world.side() + QStringLiteral("/next")).removeRecursively());
    const QStringList onlyPrevious = snapshotOf(world.side());
    QVERIFY(!installGame(world.settings()).ok());
    QVERIFY2(!QFileInfo::exists(world.game()), "a tree Tavern did not make became the game directory");
    QCOMPARE(snapshotOf(world.side()), onlyPrevious);
}

void TestInstall::linksInTheGameTreeAreNotFollowed()
{
    // Draft 36: a symbolic link in the live tree where Tavern writes its
    // own files. The stand-ins' directory points elsewhere; an update must
    // not write through it.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString plugins = world.game() + QStringLiteral("/Bin/Hearthstone_Data/Plugins");
    const QString elsewhere = world.root.filePath(QStringLiteral("elsewhere/plugins"));
    QVERIFY(QDir().mkpath(elsewhere));
    for (const QString &name : QDir(plugins).entryList(QDir::Files))
        QVERIFY(QFile::copy(plugins + u'/' + name, elsewhere + u'/' + name));
    // One library out of date there, so the stand-in installer would write.
    QVERIFY(writeFile(elsewhere + QStringLiteral("/libSecurity.so"), "an old build of the library"));
    QVERIFY(QDir(plugins).removeRecursively());
    QVERIFY(QFile::link(elsewhere, plugins));
    const QStringList outside = snapshotOf(elsewhere);
    serveBuild(world.server, world.second);
    const InstallOutcome outcome = installGame(world.settings());
    QCOMPARE(snapshotOf(elsewhere), outside);
    QVERIFY2(!outcome.ok(), "the update went ahead through a link where Tavern writes");
    QVERIFY2(outcome.error.message.contains(QLatin1String("symbolic link")), qPrintable(outcome.error.message));
    checkBlizzardFiles(world.game(), world.first);
}

void TestInstall::aLinkInPlaceOfTheCacheIsNotFollowed()
{
    // Draft 36: the Unity player's cache beside the game is a link to a real
    // directory; the player's clean-up must not empty it.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString elsewhere = world.root.filePath(QStringLiteral("elsewhere"));
    QVERIFY(writeFile(elsewhere + QStringLiteral("/unity-player/keep.txt"), "keep me"));
    QVERIFY(QDir().mkpath(world.side()));
    QVERIFY(QFile::link(elsewhere, world.side() + QStringLiteral("/cache")));
    const QStringList outside = snapshotOf(elsewhere);
    serveBuild(world.server, world.second);
    const InstallOutcome outcome = installGame(world.settings());
    QCOMPARE(snapshotOf(elsewhere), outside);
    QVERIFY(QFileInfo::exists(elsewhere + QStringLiteral("/unity-player/keep.txt")));
    QVERIFY2(!outcome.ok(), "the update went ahead with a link in the side directory");
}

void TestInstall::verifyFindsWhatTheLaunchCheckFinds()
{
    // Drafts 39 and 46: each damage below stops the game from starting; the
    // launch check sees it, so verify must see it, repair it, and the
    // installer must not call the directory up to date while it is there.
    const QStringList damages{QStringLiteral("player-mode"), QStringLiteral("client-config"), QStringLiteral("player-marker"),
                              QStringLiteral("stand-in-record")};
    for (const QString &damage : damages) {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        const QString game = world.game();
        if (damage == QLatin1String("player-mode"))
            QVERIFY(::chmod(QFile::encodeName(game + QStringLiteral("/Bin/Hearthstone.x86_64")).constData(), 0644) == 0);
        else if (damage == QLatin1String("client-config"))
            QVERIFY(QFile::remove(game + QStringLiteral("/client.config")));
        else if (damage == QLatin1String("player-marker"))
            QVERIFY(QFile::remove(game + u'/' + QLatin1String(unity::playerMarkerName)));
        else
            QVERIFY(QFile::remove(game + u'/' + QLatin1String(launch::standInMarkerName)));
        QVERIFY2(!launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest).launchable(), qPrintable(damage));

        VerifySettings check;
        check.install = world.settings();
        check.deep = true;
        check.repair = false;
        const VerifyOutcome checked = verifyGame(check);
        QVERIFY2(checked.ok(), qPrintable(checked.error.message));
        QVERIFY2(!checked.report->problems.isEmpty() || !checked.report->installProblems.isEmpty(),
                 qPrintable(damage + QStringLiteral(": verify found nothing")));
        const CommandRun cli = runTavern(cliArguments(world, QStringLiteral("verify")) << QStringLiteral("--no-repair") << QStringLiteral("--json"));
        QVERIFY2(cli.exitCode == 1, qPrintable(damage + QStringLiteral(": tavern verify --no-repair exited ") + QString::number(cli.exitCode)));

        // An install of the same build is no "already up to date" now.
        const InstallOutcome again = installGame(world.settings());
        VERIFY_INSTALLED(again);
        QVERIFY2(!again.report->upToDate, qPrintable(damage + QStringLiteral(": called up to date")));
        QVERIFY2(launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest).launchable(), qPrintable(damage));

        // And verify's own repair does it too.
        if (damage == QLatin1String("player-mode"))
            QVERIFY(::chmod(QFile::encodeName(game + QStringLiteral("/Bin/Hearthstone.x86_64")).constData(), 0600) == 0);
        else if (damage == QLatin1String("client-config"))
            QVERIFY(QFile::remove(game + QStringLiteral("/client.config")));
        else if (damage == QLatin1String("player-marker"))
            QVERIFY(QFile::remove(game + u'/' + QLatin1String(unity::playerMarkerName)));
        else
            QVERIFY(QFile::remove(game + u'/' + QLatin1String(launch::standInMarkerName)));
        check.repair = true;
        const VerifyOutcome repaired = verifyGame(check);
        QVERIFY2(repaired.ok(), qPrintable(repaired.error.message));
        QVERIFY2(repaired.report->repair.has_value(), qPrintable(damage + QStringLiteral(": no repair")));
        QVERIFY2(launch::checkLaunchable(game, launch::LaunchPurpose::SelfTest).launchable(), qPrintable(damage + QStringLiteral(" after verify")));
    }
}

void TestInstall::aStateWithoutItsFileListIsDamage()
{
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString path = world.game() + QStringLiteral("/.tavern/install.json");
    QJsonObject state = QJsonDocument::fromJson(readFile(path)).object();
    state.remove(QStringLiteral("files"));
    QVERIFY(writeFile(path, QJsonDocument(state).toJson(QJsonDocument::Compact)));
    QVERIFY(!parseState(readFile(path)).ok());
    VerifySettings check;
    check.install = world.settings();
    check.repair = false;
    const VerifyOutcome checked = verifyGame(check);
    QVERIFY(checked.ok());
    QVERIFY2(!checked.report->problems.isEmpty() || !checked.report->installProblems.isEmpty(),
             "a state without its files was reported as a sound install");
    const CommandRun cli = runTavern(cliArguments(world, QStringLiteral("verify")) << QStringLiteral("--no-repair") << QStringLiteral("--json"));
    QCOMPARE(cli.exitCode, 1);
    // A repair writes a whole state again.
    check.repair = true;
    QVERIFY(verifyGame(check).ok());
    const auto repaired = readInstallState(world.game());
    QVERIFY(repaired && repaired->has_value());
    QVERIFY((*repaired)->files.size() > 10);
    checkInstalledBuild(world, world.first);
}

void TestInstall::adoptionKeepsModesAndRefusesOddEntries()
{
    // Draft 42: installing into a directory that already holds files of
    // the user keeps their modes, and an entry the installer cannot carry
    // (a FIFO) is refused before anything changes.
    World world;
    QVERIFY(writeFile(world.game() + QStringLiteral("/private/secret.txt"), "mine"));
    QVERIFY(::chmod(QFile::encodeName(world.game() + QStringLiteral("/private")).constData(), 0700) == 0);
    QVERIFY(::chmod(QFile::encodeName(world.game() + QStringLiteral("/private/secret.txt")).constData(), 0600) == 0);
    QVERIFY(QDir().mkpath(world.game() + QStringLiteral("/Data")));
    QVERIFY(::chmod(QFile::encodeName(world.game() + QStringLiteral("/Data")).constData(), 0750) == 0);
    QVERIFY(::mkfifo(QFile::encodeName(world.game() + QStringLiteral("/private/pipe")).constData(), 0600) == 0);
    const QStringList before = snapshotOf(world.game());
    const InstallOutcome refused = installGame(world.settings());
    QVERIFY2(!refused.ok(), "a FIFO in the tree was skipped silently");
    QVERIFY2(refused.error.message.contains(QLatin1String("private/pipe")), qPrintable(refused.error.message));
    QCOMPARE(snapshotOf(world.game()), before);
    QVERIFY(!QFileInfo::exists(world.store() + QStringLiteral("/content")) || treeOf(world.store() + QStringLiteral("/content")).isEmpty());

    QVERIFY(QFile::remove(world.game() + QStringLiteral("/private/pipe")));
    VERIFY_INSTALLED(installGame(world.settings()));
    QCOMPARE(modeOf(world.game() + QStringLiteral("/private")), 0700u);
    QCOMPARE(modeOf(world.game() + QStringLiteral("/private/secret.txt")), 0600u);
    QCOMPARE(modeOf(world.game() + QStringLiteral("/Data")), 0750u);
    QCOMPARE(readFile(world.game() + QStringLiteral("/private/secret.txt")), QByteArray("mine"));
}

void TestInstall::resumeProvesWhatItReuses()
{
    // Draft 44: what an interrupted run left (a staged file, an object in
    // the store) is used again only once its bytes are proven.
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        settings.checkpoint = [](QStringView name) -> Status {
            return name == u"fetched" ? Status(makeError(ErrorKind::Io, QStringLiteral("stop after the download"))) : Status{};
        };
        QVERIFY(!installGame(settings).ok());
        const QString staged = world.side() + QStringLiteral("/next/Data/OSX/new.unity3d");
        QByteArray bytes = readFile(staged);
        QVERIFY(!bytes.isEmpty());
        bytes[100] = char(bytes.at(100) ^ 0x55);
        QFile file(staged);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.seek(100));
        QCOMPARE(file.write(bytes.mid(100, 1)), qint64(1));
        file.close();
        VERIFY_INSTALLED(installGame(world.settings()));
        checkBlizzardFiles(world.game(), world.second);
    }
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        settings.checkpoint = [](QStringView name) -> Status {
            return name == u"staged" ? Status(makeError(ErrorKind::Io, QStringLiteral("stop before the download"))) : Status{};
        };
        QVERIFY(!installGame(settings).ok());
        // An object an earlier run stored, changed on disk since (same name,
        // same size).
        const QList<SyntheticObject> needed = neededNewObjects(world.second, world.first);
        QVERIFY(!needed.isEmpty());
        const SyntheticObject &object = needed.front();
        const QString hex = toHex(object.contentKey);
        const QString inStore = world.store() + QStringLiteral("/content/") + hex.left(2) + u'/' + hex;
        QVERIFY(writeFile(inStore, QByteArray(qsizetype(object.contentSize), 'x')));
        VERIFY_INSTALLED(installGame(world.settings()));
        checkBlizzardFiles(world.game(), world.second);
    }
}

void TestInstall::storeAndGameMustBeApart()
{
    // Draft 34: the store may not be the game directory, its parent or a
    // directory holding them, nor lie inside the game directory; the game
    // directory may not be the home directory or one above it.
    World world;
    const QByteArray savedHome = qgetenv("HOME");
    const QString home = world.root.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(home));
    qputenv("HOME", QFile::encodeName(home));
    const auto restore = qScopeGuard([&savedHome] { qputenv("HOME", savedHome); });
    QVERIFY(writeFile(home + QStringLiteral("/Documents/letter.txt"), "dear"));
    const QStringList homeBefore = snapshotOf(home);
    for (const QString &store : {world.game(), QFileInfo(world.game()).absolutePath(), world.root.path(),
                                 world.game() + QStringLiteral("/store")}) {
        InstallSettings settings = world.settings();
        settings.storeRoot = store;
        const InstallOutcome outcome = installGame(settings);
        QVERIFY2(!outcome.ok(), qPrintable(QStringLiteral("store ") + store + QStringLiteral(" was accepted")));
    }
    for (const QString &game : {home, home + QStringLiteral("/.")}) {
        InstallSettings settings = world.settings();
        settings.gameDir = game;
        const InstallOutcome outcome = installGame(settings);
        QVERIFY2(!outcome.ok(), qPrintable(QStringLiteral("game directory ") + game + QStringLiteral(" was accepted")));
    }
    QCOMPARE(snapshotOf(home), homeBefore);
}

namespace {

std::span<const unsigned char> bytesOf(const QByteArray &bytes)
{
    return {reinterpret_cast<const unsigned char *>(bytes.constData()), std::size_t(bytes.size())};
}

} // namespace

void TestInstall::tokenChangesDuringAnUpdateAreKept()
{
    // Drafts 37 and 43: the user logs out, or logs in again, while an update
    // is half done (stopped after the user's files were carried, or after
    // the switch before its clean-up); the finished update keeps exactly
    // the last decision. Login and logout go through the token's place
    // (src/game/tokenplace.h), as the login code does.
    // Made-up logins of this process's user: only those are replaced or
    // removed (the check logout makes).
    const auto loginOf = [](const char *text) {
        const auto user = game::currentGameUser();
        auto token = game::tokenFromCallback(QByteArray("blizzard-hearthstone://localhost:0/?ST=") + text);
        if (!user || !token)
            return QByteArray();
        const auto bytes = game::encryptToken(token.value(), user.value().name());
        return bytes ? QByteArray(reinterpret_cast<const char *>(bytes->bytes().data()), qsizetype(bytes->size())) : QByteArray();
    };
    const QByteArray first = loginOf("EU-FICTIONAL-FIRST");
    const QByteArray second = loginOf("EU-FICTIONAL-SECOND");
    QVERIFY(!first.isEmpty() && !second.isEmpty());
    for (const QString &stopAt : {QStringLiteral("carried"), QStringLiteral("exchanged")}) {
        for (const QString &change : {QStringLiteral("logout"), QStringLiteral("login")}) {
            const QString label = change + QStringLiteral(" at ") + stopAt;
            World world;
            VERIFY_INSTALLED(installGame(world.settings()));
            const QString game = world.game();
            QVERIFY(game::storeToken(game, bytesOf(first)).ok());
            QCOMPARE(readFile(game + QStringLiteral("/token")), first);
            serveBuild(world.server, world.second);
            InstallSettings settings = world.settings();
            settings.checkpoint = [stopAt](QStringView name) -> Status {
                return name == stopAt ? Status(makeError(ErrorKind::Io, QStringLiteral("stop at ") + stopAt)) : Status{};
            };
            QVERIFY2(!installGame(settings).ok(), qPrintable(label));
            if (change == QLatin1String("logout"))
                QVERIFY(game::forgetToken(game).ok());
            else
                QVERIFY(game::storeToken(game, bytesOf(second)).ok());
            const InstallOutcome finished = installGame(world.settings());
            QVERIFY2(finished.ok(), qPrintable(label + QStringLiteral(": ") + finished.error.message));
            checkInstalledBuild(world, world.second);
            if (change == QLatin1String("logout")) {
                QVERIFY2(!game::tokenStored(game), qPrintable(label + QStringLiteral(": the token came back")));
                QVERIFY2(readFile(game + QStringLiteral("/token")).isEmpty(), qPrintable(label + QStringLiteral(": the game would read a token")));
            } else {
                QVERIFY2(readFile(game + QStringLiteral("/token")) == second, qPrintable(label + QStringLiteral(": the new login was lost")));
            }
            // Nothing but the token's own file is left beside the game.
            QStringList beside = besideTheGame(world);
            beside.removeAll(QStringLiteral(".hs.tavern-token (48 bytes)"));
            beside.removeAll(QStringLiteral(".hs.tavern-token"));
            QVERIFY2(beside.isEmpty(), qPrintable(label + QStringLiteral(": left beside the game directory: ") + beside.join(u',')));
        }
    }
}

void TestInstall::aLoginDuringTheFirstInstallIsKept()
{
    const auto user = game::currentGameUser();
    QVERIFY(user.ok());
    const auto parsed = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-FIRST-INSTALL");
    QVERIFY(parsed.ok());
    const auto encrypted = game::encryptToken(parsed.value(), user->name());
    QVERIFY(encrypted.ok());
    const QByteArray token(reinterpret_cast<const char *>(encrypted->bytes().data()), qsizetype(encrypted->size()));
    {
        // Through the token's place: the game directory is not made.
        World world;
        InstallSettings settings = world.settings();
        settings.checkpoint = [&world, &token](QStringView name) -> Status {
            if (name == u"staged") {
                if (!game::storeToken(world.game(), bytesOf(token)).ok() || QFileInfo::exists(world.game()))
                    return makeError(ErrorKind::Io, QStringLiteral("the login made the game directory"));
            }
            return {};
        };
        VERIFY_INSTALLED(installGame(settings));
        QCOMPARE(readFile(world.game() + QStringLiteral("/token")), token);
    }
    {
        // A login of the earlier rule makes the directory and a token file
        // in it while the first install runs: the install takes it over.
        World world;
        InstallSettings settings = world.settings();
        settings.checkpoint = [&world, &token](QStringView name) -> Status {
            if (name == u"staged" && !writeFile(world.game() + QStringLiteral("/token"), token))
                return makeError(ErrorKind::Io, QStringLiteral("cannot write the token"));
            return {};
        };
        const InstallOutcome outcome = installGame(settings);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QCOMPARE(readFile(world.game() + QStringLiteral("/token")), token);
        checkInstalledBuild(world, world.first);
    }
    {
        // Something else appeared there: the switch stops, nothing of it is
        // touched, and once it is gone the next run finishes.
        World world;
        InstallSettings settings = world.settings();
        settings.checkpoint = [&world](QStringView name) -> Status {
            if (name == u"staged" && !writeFile(world.game() + QStringLiteral("/mine.txt"), "mine"))
                return makeError(ErrorKind::Io, QStringLiteral("cannot write"));
            return {};
        };
        const InstallOutcome outcome = installGame(settings);
        QVERIFY(!outcome.ok());
        QVERIFY2(outcome.error.message.contains(QLatin1String("mine.txt")), qPrintable(outcome.error.message));
        QCOMPARE(readFile(world.game() + QStringLiteral("/mine.txt")), QByteArray("mine"));
        QVERIFY(QFile::rename(world.game() + QStringLiteral("/mine.txt"), world.root.filePath(QStringLiteral("mine.txt"))));
        QVERIFY(QDir().rmdir(world.game()));
        VERIFY_INSTALLED(installGame(world.settings()));
        checkInstalledBuild(world, world.first);
    }
}

namespace {

// Replaces a file the way an editor saves it: a new file renamed over the
// old one (a new inode).
bool replaceAtomically(const QString &path, const QByteArray &bytes)
{
    const QString part = path + QStringLiteral(".editor-save");
    return writeFile(part, bytes) && ::rename(QFile::encodeName(part).constData(), QFile::encodeName(path).constData()) == 0;
}

Status stopAt(QStringView name, QStringView point)
{
    return name == point ? Status(makeError(ErrorKind::Io, QStringLiteral("stop at ") + point.toString())) : Status{};
}

QByteArray xattrOf(const QString &path, const char *name)
{
    QByteArray value(4096, Qt::Uninitialized);
    const ssize_t length = ::lgetxattr(QFile::encodeName(path).constData(), name, value.data(), std::size_t(value.size()));
    return length < 0 ? QByteArray() : value.left(length);
}

// A POSIX access list in the kernel's xattr form (version 2, then tag,
// permissions and id per entry, sorted by tag): the owner, one more user,
// the group, the mask and the others.
QByteArray aclBytes(quint32 user, quint16 userPerm, quint16 maskPerm)
{
    QByteArray bytes;
    const auto put = [&bytes](quint64 value, int size) {
        for (int i = 0; i < size; ++i)
            bytes.append(char((value >> (8 * i)) & 0xff));
    };
    put(2, 4);
    const quint32 undefined = 0xffffffffu;
    const struct {
        quint16 tag, perm;
        quint32 id;
    } entries[] = {{0x01, 7, undefined}, {0x02, userPerm, user}, {0x04, 0, undefined}, {0x10, maskPerm, undefined}, {0x20, 0, undefined}};
    for (const auto &entry : entries) {
        put(entry.tag, 2);
        put(entry.perm, 2);
        put(entry.id, 4);
    }
    return bytes;
}

} // namespace

void TestInstall::myChangesDuringAPausedUpdateWin()
{
    // Files the installer does not manage (mine, the
    // game's own) that change while an update is half done. The live tree
    // wins over the copy carried earlier: a replaced file keeps its new
    // bytes, a deleted file or directory stays deleted, a new one is there.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString game = world.game();
    QVERIFY(writeFile(game + QStringLiteral("/my-settings.txt"), "old"));
    QVERIFY(writeFile(game + QStringLiteral("/notes/gone.txt"), "to be deleted"));
    QVERIFY(writeFile(game + QStringLiteral("/keep.txt"), "kept"));
    QVERIFY(writeFile(game + QStringLiteral("/Logs/today.log"), "line 1\n"));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.checkpoint = [](QStringView name) { return stopAt(name, u"carried"); };
    QVERIFY(!installGame(settings).ok());
    QVERIFY(replaceAtomically(game + QStringLiteral("/my-settings.txt"), "new"));
    QVERIFY(QDir(game + QStringLiteral("/notes")).removeRecursively());
    QVERIFY(writeFile(game + QStringLiteral("/added.txt"), "added"));
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    QCOMPARE(readFile(game + QStringLiteral("/my-settings.txt")), QByteArray("new"));
    QVERIFY2(!QFileInfo::exists(game + QStringLiteral("/notes")), "a directory I deleted came back");
    QCOMPARE(readFile(game + QStringLiteral("/added.txt")), QByteArray("added"));
    QCOMPARE(readFile(game + QStringLiteral("/keep.txt")), QByteArray("kept"));

    // Within one run, after the carry (while the player or the parts are
    // made): the same rules.
    serveBuild(world.server, world.first);
    settings.checkpoint = [&game](QStringView name) -> Status {
        if (name == u"parts") {
            if (!replaceAtomically(game + QStringLiteral("/my-settings.txt"), "newer") || !QFile::remove(game + QStringLiteral("/keep.txt"))
                || !replaceAtomically(game + QStringLiteral("/Logs/today.log"), "line 1\nline 2\n"))
                return makeError(ErrorKind::Io, QStringLiteral("cannot change my files"));
        }
        return {};
    };
    VERIFY_INSTALLED(installGame(settings));
    checkInstalledBuild(world, world.first);
    QCOMPARE(readFile(game + QStringLiteral("/my-settings.txt")), QByteArray("newer"));
    QVERIFY2(!QFileInfo::exists(game + QStringLiteral("/keep.txt")), "a file I deleted came back");
    QCOMPARE(readFile(game + QStringLiteral("/Logs/today.log")), QByteArray("line 1\nline 2\n"));
    VERIFY_NOTHING_BESIDE(world, "after the update");
}

void TestInstall::theSwitchProvesWhatItReplaces()
{
    // The game directory is moved away during an update
    // and another directory takes its name: the switch must not exchange it
    // and delete it as the replaced tree.
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        const QString away = world.root.filePath(QStringLiteral("away"));
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        settings.checkpoint = [&world, &away](QStringView name) -> Status {
            if (name == u"state-written") {
                if (!QDir().rename(world.game(), away) || !writeFile(world.game() + QStringLiteral("/mine.txt"), "mine"))
                    return makeError(ErrorKind::Io, QStringLiteral("cannot swap the directories"));
            }
            return {};
        };
        const InstallOutcome outcome = installGame(settings);
        QVERIFY2(!outcome.ok(), "the install switched in over a directory it did not replace");
        QCOMPARE(readFile(world.game() + QStringLiteral("/mine.txt")), QByteArray("mine"));
        checkBlizzardFiles(away, world.first);
        QVERIFY2(outcome.error.message.contains(world.game()), qPrintable(outcome.error.message));
    }
    // The same with the two-rename fallback.
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        const QString away = world.root.filePath(QStringLiteral("away"));
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        settings.withoutExchange = true;
        settings.checkpoint = [&world, &away](QStringView name) -> Status {
            if (name == u"state-written") {
                if (!QDir().rename(world.game(), away) || !writeFile(world.game() + QStringLiteral("/mine.txt"), "mine"))
                    return makeError(ErrorKind::Io, QStringLiteral("cannot swap the directories"));
            }
            return {};
        };
        QVERIFY2(!installGame(settings).ok(), "the fallback switched in over a directory it did not replace");
        QCOMPARE(readFile(world.game() + QStringLiteral("/mine.txt")), QByteArray("mine"));
        checkBlizzardFiles(away, world.first);
    }
    // Something of mine put into the side directory after the run's
    // recovery: the final clean-up leaves it there.
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        const QByteArray photo = randomBytes(5000, 91);
        settings.checkpoint = [&world, &photo](QStringView name) -> Status {
            if (name == u"parts" && !writeFile(world.side() + QStringLiteral("/photos/beach.jpg"), photo))
                return makeError(ErrorKind::Io, QStringLiteral("cannot write"));
            return {};
        };
        VERIFY_INSTALLED(installGame(settings));
        checkInstalledBuild(world, world.second);
        QCOMPARE(readFile(world.side() + QStringLiteral("/photos/beach.jpg")), photo);
    }
}

void TestInstall::theRootKeepsItsModeAndAccessLists()
{
    // The game directory's own mode and POSIX access
    // lists survive an update (the staged tree takes the root's place), and
    // a file of mine under .tavern is not discarded with the old tree.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString game = world.game();
    QVERIFY(::chmod(QFile::encodeName(game).constData(), 0710) == 0);
    const quint32 other = quint32(::getuid()) + 4242;
    const QByteArray access = aclBytes(other, 5, 5);
    const QByteArray defaults = aclBytes(other, 7, 7);
    const bool acls = ::lsetxattr(QFile::encodeName(game).constData(), "system.posix_acl_access", access.constData(), std::size_t(access.size()), 0) == 0
                      && ::lsetxattr(QFile::encodeName(game).constData(), "system.posix_acl_default", defaults.constData(),
                                     std::size_t(defaults.size()), 0)
                             == 0;
    if (!acls)
        qInfo("this file system takes no POSIX access lists; only the mode is checked");
    const quint32 mode = modeOf(game);
    const QByteArray accessBefore = xattrOf(game, "system.posix_acl_access");
    const QByteArray defaultBefore = xattrOf(game, "system.posix_acl_default");
    QVERIFY(writeFile(game + QStringLiteral("/.tavern/my-notes.txt"), "notes of mine"));
    serveBuild(world.server, world.second);
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    QCOMPARE(modeOf(game), mode);
    QCOMPARE(xattrOf(game, "system.posix_acl_access"), accessBefore);
    QCOMPARE(xattrOf(game, "system.posix_acl_default"), defaultBefore);
    QCOMPARE(readFile(game + QStringLiteral("/.tavern/my-notes.txt")), QByteArray("notes of mine"));

    // A first install into an existing directory of mine keeps its mode.
    World adopted;
    QVERIFY(writeFile(adopted.game() + QStringLiteral("/mine.txt"), "mine"));
    QVERIFY(::chmod(QFile::encodeName(adopted.game()).constData(), 0700) == 0);
    VERIFY_INSTALLED(installGame(adopted.settings()));
    QCOMPARE(modeOf(adopted.game()), 0700u);
}

void TestInstall::removalsInTheStagedTreeDoNotFollowLinks()
{
    // A staged file that must go is removed through the
    // staged tree's handle; a link planted in place of one of its
    // directories is not followed into another tree.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.checkpoint = [](QStringView name) { return stopAt(name, u"fetched"); };
    QVERIFY(!installGame(settings).ok());
    const QString osx = world.side() + QStringLiteral("/next/Data/OSX");
    QVERIFY(QFileInfo(osx).isDir());
    // The staged directory moved out (so every other file is still found
    // through the link) and one file in it replaced by one of mine.
    const QString elsewhere = world.root.filePath(QStringLiteral("elsewhere"));
    QVERIFY(QDir().rename(osx, elsewhere));
    QVERIFY(QFile::remove(elsewhere + QStringLiteral("/changed.unity3d")));
    QVERIFY(writeFile(elsewhere + QStringLiteral("/changed.unity3d"), "a file of mine, not the game's"));
    QVERIFY(QFile::link(elsewhere, osx));
    // The two files before it in that directory damaged in the live tree
    // (one byte more), so the run reaches the removal without first making
    // a directory there.
    for (const char *name : {"cards0.unity3d", "cards1.unity3d"}) {
        QFile damaged(world.game() + QStringLiteral("/Data/OSX/") + QLatin1String(name));
        QVERIFY(damaged.open(QIODevice::Append));
        QCOMPARE(damaged.write("x"), qint64(1));
    }
    const QStringList outside = snapshotOf(elsewhere);
    const InstallOutcome resumed = installGame(world.settings());
    QCOMPARE(snapshotOf(elsewhere), outside);
    QCOMPARE(readFile(elsewhere + QStringLiteral("/changed.unity3d")), QByteArray("a file of mine, not the game's"));
    QVERIFY2(!resumed.ok(), "the update went ahead through a link in the staged tree");
}

void TestInstall::aDamagedSharedFileIsFetchedAgain()
{
    // A file hard-linked between the live and the staged
    // tree is damaged while the update waits. Its journal line is no proof
    // now: it is fetched again in the same run instead of being copied
    // onto itself, and the update finishes.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.checkpoint = [](QStringView name) { return stopAt(name, u"fetched"); };
    QVERIFY(!installGame(settings).ok());
    const QString live = world.game() + QStringLiteral("/Data/OSX/cards0.unity3d");
    QCOMPARE(inodeOf(live), inodeOf(world.side() + QStringLiteral("/next/Data/OSX/cards0.unity3d")));
    QFile file(live);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.seek(1000));
    const char byte = file.peek(1).at(0);
    QCOMPARE(file.write(QByteArray(1, char(byte ^ 0x5a))), qint64(1));
    file.close();
    const InstallOutcome resumed = installGame(world.settings());
    QVERIFY2(resumed.ok(), qPrintable(resumed.error.message));
    checkInstalledBuild(world, world.second);
}

void TestInstall::anOldStyleInterruptedSwitchIsRolledBack()
{
    // An older Tavern wrote no transaction record. Its
    // fallback switch stopped between the renames leaves the game directory
    // missing and the complete previous install in previous/, which is
    // moved back; a tree there that is not a whole install is left alone
    // with words saying what to move where.
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        QVERIFY(QDir().mkpath(world.side()));
        QVERIFY(QDir().rename(world.game(), world.side() + QStringLiteral("/previous")));
        serveBuild(world.server, world.second);
        const InstallOutcome outcome = installGame(world.settings());
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        checkInstalledBuild(world, world.second);
        QVERIFY(!QFileInfo::exists(world.side()));
    }
    {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        QVERIFY(QDir().mkpath(world.side()));
        const QString previous = world.side() + QStringLiteral("/previous");
        QVERIFY(QDir().rename(world.game(), previous));
        QVERIFY(writeFile(previous + QStringLiteral("/.tavern/install.json"), "{\"format\": 1}"));
        const QStringList before = snapshotOf(world.side());
        const InstallOutcome refused = installGame(world.settings());
        QVERIFY(!refused.ok());
        QCOMPARE(snapshotOf(world.side()), before);
        QVERIFY(!QFileInfo::exists(world.game()));
        QVERIFY2(refused.error.message.contains(previous) && refused.error.message.contains(world.game()),
                 qPrintable(refused.error.message));
    }
}

void TestInstall::aPartialStateThatLostItsRowsIsDamage()
{
    // A partial install (--only) whose state lost every
    // row of the game's files is no sound install with nothing to check; a
    // selection that matched nothing when it was planned still is one.
    World world;
    InstallSettings settings = world.settings();
    settings.only = {QStringLiteral("Strings/")};
    VERIFY_INSTALLED(installGame(settings));
    const QString path = world.game() + QStringLiteral("/.tavern/install.json");
    QJsonObject state = QJsonDocument::fromJson(readFile(path)).object();
    QJsonArray kept;
    for (const QJsonValue &row : state.value(QStringLiteral("files")).toArray())
        if (row.toArray().at(5).toString() != QLatin1String("blizzard"))
            kept.append(row);
    const qsizetype rows = state.value(QStringLiteral("files")).toArray().size();
    QVERIFY(kept.size() < rows);
    state.insert(QStringLiteral("files"), kept);
    QVERIFY(writeFile(path, QJsonDocument(state).toJson(QJsonDocument::Compact)));
    VerifySettings check;
    check.install = settings;
    check.deep = true;
    check.repair = false;
    const VerifyOutcome checked = verifyGame(check);
    QVERIFY2(checked.ok(), qPrintable(checked.error.message));
    QVERIFY2(!checked.report->problems.isEmpty() || !checked.report->installProblems.isEmpty(),
             qPrintable(QStringLiteral("a partial state without its rows: %1 checked, nothing found").arg(checked.report->checked)));
    check.repair = true;
    const VerifyOutcome repaired = verifyGame(check);
    QVERIFY2(repaired.ok(), qPrintable(repaired.error.message));
    check.repair = false;
    const VerifyOutcome after = verifyGame(check);
    QVERIFY(after.ok() && after.report->problems.isEmpty() && after.report->installProblems.isEmpty());
    QCOMPARE(after.report->checked, rows);

    World empty;
    InstallSettings nothing = empty.settings();
    nothing.only = {QStringLiteral("nothing/")};
    const InstallOutcome none = installGame(nothing);
    VERIFY_INSTALLED(none);
    QCOMPARE(none.report->files, 0);
    VerifySettings checkEmpty;
    checkEmpty.install = nothing;
    checkEmpty.deep = true;
    checkEmpty.repair = false;
    const VerifyOutcome emptyChecked = verifyGame(checkEmpty);
    QVERIFY(emptyChecked.ok());
    QVERIFY2(emptyChecked.report->problems.isEmpty() && emptyChecked.report->installProblems.isEmpty(),
             "a selection that matched nothing was called damage");
}

void TestInstall::aDamagedClientConfigIsRepairedKeepingMyLines()
{
    // The installer's side: an EU install whose
    // client.config holds only an unreachable Aurora.Env and a line of mine.
    // verify finds it, install is not "up to date" with it, and both write
    // Tavern's entries again and keep my line.
    const auto damage = [](const QString &game) {
        return writeFile(game + QStringLiteral("/client.config"), "Aurora.Env=offline.invalid\nMy.Own.Setting=7\n");
    };
    const auto sound = [](const QString &game) {
        const QByteArray text = readFile(game + QStringLiteral("/client.config"));
        return game::clientConfigProblem(text, game::Region::Eu, u"enUS").isEmpty() && text.contains("My.Own.Setting=7\n")
               && !text.contains("offline.invalid");
    };
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    QVERIFY(damage(world.game()));
    VerifySettings check;
    check.install = world.settings();
    check.deep = true;
    check.repair = false;
    const VerifyOutcome checked = verifyGame(check);
    QVERIFY(checked.ok());
    QVERIFY2(!checked.report->problems.isEmpty() || !checked.report->installProblems.isEmpty(), "verify found nothing wrong");
    const InstallOutcome again = installGame(world.settings());
    VERIFY_INSTALLED(again);
    QVERIFY2(!again.report->upToDate, "called up to date");
    QVERIFY2(sound(world.game()), readFile(world.game() + QStringLiteral("/client.config")).constData());
    QVERIFY(damage(world.game()));
    check.repair = true;
    const VerifyOutcome repaired = verifyGame(check);
    QVERIFY2(repaired.ok(), qPrintable(repaired.error.message));
    QVERIFY2(sound(world.game()), readFile(world.game() + QStringLiteral("/client.config")).constData());
}

void TestInstall::cancellingStopsTheMetadataRequests()
{
    // A cancel (the window closing) ends the install's
    // and verify's metadata requests at once: the versions table, a config,
    // the archive indexes, each one answered by a server that never answers.
    struct Case {
        const char *what;
        std::function<QByteArray(const World &)> path;
        bool verify = false;
    };
    const QList<Case> cases{
        {"versions", [](const World &) { return QByteArray("/hsb/versions"); }},
        {"build config", [](const World &world) {
             for (auto it = world.first.whole.cbegin(); it != world.first.whole.cend(); ++it)
                 if (it.key().contains("/config/") && it.value().startsWith("# Build"))
                     return it.key();
             return QByteArray();
         }},
        {"archive index", [](const World &world) {
             for (auto it = world.first.whole.cbegin(); it != world.first.whole.cend(); ++it)
                 if (it.key().endsWith(".index"))
                     return it.key();
             return QByteArray();
         }},
        {"versions (verify)", [](const World &) { return QByteArray("/hsb/versions"); }, true},
    };
    for (const Case &item : cases) {
        World world;
        const QByteArray path = item.path(world);
        QVERIFY2(!path.isEmpty(), item.what);
        world.server.route(path, Script{.headerDelayMs = 600000});
        CancelToken token;
        InstallSettings settings = world.settings();
        settings.cancel = &token;
        // Cancelled 100 ms after the request reached the server.
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
            if (world.server.hitCount(path) > 0) {
                poll.stop();
                QTimer::singleShot(100ms, &poll, [&token] { token.cancel(); });
            }
        });
        poll.start(5);
        QElapsedTimer clock;
        clock.start();
        bool cancelled = false;
        if (item.verify) {
            // A directory without a state plans the current build first.
            QVERIFY(QDir().mkpath(world.game()));
            VerifySettings check;
            check.install = settings;
            const VerifyOutcome outcome = verifyGame(check);
            cancelled = !outcome.ok() && outcome.cancelled;
        } else {
            const InstallOutcome outcome = installGame(settings);
            cancelled = !outcome.ok() && outcome.cancelled;
        }
        const qint64 took = clock.elapsed();
        QVERIFY2(world.server.hitCount(path) > 0, item.what);
        QVERIFY2(cancelled, item.what);
        QVERIFY2(took < 1500, qPrintable(QStringLiteral("%1: the cancel took %2 ms").arg(QLatin1String(item.what)).arg(took)));
    }
}

void TestInstall::theKillTestDriverEmptiesOnlyItsOwnDirectory()
{
    // The kill test's driver, run by hand with --work
    // naming a directory of mine, must leave it as it is; a new directory it
    // makes carries its marker.
    const QString driver = QStringLiteral(TAVERN_BUILD_ROOT "/tests/killtest/tavern-kill-test");
    if (!QFileInfo(driver).isExecutable())
        QSKIP("the kill test's driver is not built here");
    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());
    const QString mine = scratch.filePath(QStringLiteral("mine"));
    QVERIFY(writeFile(mine + QStringLiteral("/letter.txt"), "dear"));
    const QStringList before = snapshotOf(mine);
    const auto runDriver = [&driver](const QString &work) {
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        process.setProcessEnvironment(environment);
        process.start(driver, {QStringLiteral("--tavern"), QStringLiteral("/nonexistent/tavern"), QStringLiteral("--stand-ins"), standInsDir(),
                               QStringLiteral("--work"), work, QStringLiteral("--rounds"), QStringLiteral("1")});
        process.waitForFinished(60000);
        return std::pair<int, QString>(process.exitCode(), QString::fromUtf8(process.readAllStandardError()));
    };
    const auto [status, said] = runDriver(mine);
    QCOMPARE(status, 2);
    QCOMPARE(snapshotOf(mine), before);
    QVERIFY2(said.contains(mine), qPrintable(said));
    // A link in place of the directory: refused, the target untouched.
    const QString link = scratch.filePath(QStringLiteral("link"));
    QVERIFY(QFile::link(mine, link));
    QCOMPARE(runDriver(link).first, 2);
    QCOMPARE(snapshotOf(mine), before);
    // A new one is made and marked; the run itself then fails (no tavern).
    const QString fresh = scratch.filePath(QStringLiteral("fresh/work"));
    runDriver(fresh);
    QVERIFY(QFileInfo(fresh + QStringLiteral("/.tavern-workdir")).isFile());
    // The driver keeps to the scripts' allowed places
    // (build/ and the temporary directory). A marked directory elsewhere is
    // still not its own: here the temporary directory is another one.
    const QString marked = scratch.filePath(QStringLiteral("marked"));
    QVERIFY(writeFile(marked + QStringLiteral("/.tavern-workdir"), "Tavern work directory: planted.\n"));
    QVERIFY(writeFile(marked + QStringLiteral("/letter.txt"), "dear"));
    const QStringList markedBefore = snapshotOf(marked);
    QVERIFY(QDir().mkpath(scratch.filePath(QStringLiteral("tmp"))));
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TMPDIR"), scratch.filePath(QStringLiteral("tmp")));
    process.setProcessEnvironment(environment);
    process.start(driver, {QStringLiteral("--tavern"), QStringLiteral("/nonexistent/tavern"), QStringLiteral("--stand-ins"), standInsDir(),
                           QStringLiteral("--work"), marked, QStringLiteral("--rounds"), QStringLiteral("1")});
    QVERIFY(process.waitForFinished(60000));
    QCOMPARE(process.exitCode(), 2);
    QCOMPARE(snapshotOf(marked), markedBefore);
    const QString refusal = QString::fromUtf8(process.readAllStandardError());
    QVERIFY2(refusal.contains(QStringLiteral("is not under")), qPrintable(refusal));
}

void TestInstall::myFilesUnderTavernAndPluginsAreReconciled()
{
    // Files of mine under .tavern and in the stand-ins'
    // directory are mine like any other. An edit, a deletion and an
    // addition there while an update waits, or while it runs, all survive
    // the switch; Tavern's own files there are still Tavern's.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString game = world.game();
    const QString plugins = game + u'/' + QLatin1String(launch::pluginsDir);
    const QString notes = game + QStringLiteral("/.tavern/my-notes.txt");
    const QString notesGone = game + QStringLiteral("/.tavern/gone.txt");
    const QString plugin = plugins + QStringLiteral("/my-plugin.cfg");
    const QString pluginGone = plugins + QStringLiteral("/old-plugin.cfg");
    QVERIFY(writeFile(notes, "old notes"));
    QVERIFY(writeFile(notesGone, "to be deleted"));
    QVERIFY(writeFile(plugin, "old plugin"));
    QVERIFY(writeFile(pluginGone, "to be deleted"));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.checkpoint = [](QStringView name) { return stopAt(name, u"carried"); };
    QVERIFY(!installGame(settings).ok());
    QVERIFY(replaceAtomically(notes, "new notes"));
    QVERIFY(QFile::remove(notesGone));
    QVERIFY(replaceAtomically(plugin, "new plugin"));
    QVERIFY(QFile::remove(pluginGone));
    QVERIFY(writeFile(game + QStringLiteral("/.tavern/added.txt"), "added"));
    QVERIFY(writeFile(plugins + QStringLiteral("/added.cfg"), "added"));
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    QCOMPARE(readFile(notes), QByteArray("new notes"));
    QVERIFY2(!QFileInfo::exists(notesGone), "a file of mine under .tavern I deleted came back");
    QCOMPARE(readFile(plugin), QByteArray("new plugin"));
    QVERIFY2(!QFileInfo::exists(pluginGone), "a file of mine among the stand-ins I deleted came back");
    QCOMPARE(readFile(game + QStringLiteral("/.tavern/added.txt")), QByteArray("added"));
    QCOMPARE(readFile(plugins + QStringLiteral("/added.cfg")), QByteArray("added"));

    // Within one run, after the carry.
    serveBuild(world.server, world.first);
    settings.checkpoint = [&](QStringView name) -> Status {
        if (name == u"parts" && (!replaceAtomically(notes, "newer notes") || !QFile::remove(plugin)
                                 || !writeFile(game + QStringLiteral("/.tavern/later.txt"), "later")))
            return makeError(ErrorKind::Io, QStringLiteral("cannot change my files"));
        return {};
    };
    VERIFY_INSTALLED(installGame(settings));
    checkInstalledBuild(world, world.first);
    QCOMPARE(readFile(notes), QByteArray("newer notes"));
    QVERIFY2(!QFileInfo::exists(plugin), "a file of mine among the stand-ins I deleted came back");
    QCOMPARE(readFile(game + QStringLiteral("/.tavern/later.txt")), QByteArray("later"));
    VERIFY_NOTHING_BESIDE(world, "after the update");
}

void TestInstall::theSwitchPublishesOnlyTheTreeItStaged()
{
    // The staged tree is moved away just before the
    // switch and another directory takes its name. The switch publishes the
    // tree the install staged or nothing: never the stranger, and the
    // installed game stays as it is. With the exchange and with the
    // two-rename fallback.
    for (const bool exchange : {true, false}) {
        World world;
        VERIFY_INSTALLED(installGame(world.settings()));
        serveBuild(world.server, world.second);
        InstallSettings settings = world.settings();
        settings.withoutExchange = !exchange;
        const QString next = world.side() + QStringLiteral("/next");
        const QString moved = world.root.filePath(QStringLiteral("staged-elsewhere"));
        settings.checkpoint = [&](QStringView name) -> Status {
            if (name == u"state-written" && (!QDir().rename(next, moved) || !writeFile(next + QStringLiteral("/planted.txt"), "planted")))
                return makeError(ErrorKind::Io, QStringLiteral("cannot swap the staged tree"));
            return {};
        };
        const InstallOutcome outcome = installGame(settings);
        const QString label = exchange ? QStringLiteral("exchange") : QStringLiteral("fallback");
        QVERIFY2(!outcome.ok(), qPrintable(label + QStringLiteral(": published a tree it did not stage")));
        QVERIFY2(!QFileInfo::exists(world.game() + QStringLiteral("/planted.txt")), qPrintable(label));
        checkBlizzardFiles(world.game(), world.first);
        QCOMPARE(readFile(next + QStringLiteral("/planted.txt")), QByteArray("planted"));
        QVERIFY2(outcome.error.message.contains(next), qPrintable(outcome.error.message));
    }
}

void TestInstall::aCacheOfMineBesideTheGameIsLeftAlone()
{
    // A directory of mine named cache in the side
    // directory, made while an update waits, is not taken for the Unity
    // package's cache of the recorded transaction: nothing in it is
    // deleted.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.checkpoint = [](QStringView name) { return stopAt(name, u"fetched"); };
    QVERIFY(!installGame(settings).ok());
    const QString mine = world.side() + QStringLiteral("/cache/holiday.txt");
    QVERIFY(writeFile(mine, "mine"));
    const InstallOutcome outcome = installGame(world.settings());
    QCOMPARE(readFile(mine), QByteArray("mine"));
    QVERIFY2(!outcome.ok(), "the update used a directory of mine as its cache");
    QVERIFY2(outcome.error.message.contains(world.side() + QStringLiteral("/cache")), qPrintable(outcome.error.message));
    // Moved away, the update finishes.
    QVERIFY(QDir().rename(world.side() + QStringLiteral("/cache"), world.root.filePath(QStringLiteral("my-cache"))));
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    VERIFY_NOTHING_BESIDE(world, "after the update");
}

void TestInstall::aKillWhileTheCacheGetsItsRecordIsResumed()
{
    // Stopped after the cache's record is written and flushed but before it
    // has its name (the point "cache-record", the moment a kill inside the
    // record's write hits): the next run finishes, on a first install and on
    // an update, and leaves nothing beside the game.
    World world;
    InstallSettings stopped = world.settings();
    stopped.checkpoint = [](QStringView name) { return stopAt(name, u"cache-record"); };
    const InstallOutcome first = installGame(stopped);
    QVERIFY2(!first.ok() && first.error.message.contains(QStringLiteral("cache-record")), qPrintable(first.error.message));
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.first);
    VERIFY_NOTHING_BESIDE(world, "first install after a stop at cache-record");

    serveBuild(world.server, world.second);
    const InstallOutcome update = installGame(stopped);
    QVERIFY2(!update.ok() && update.error.message.contains(QStringLiteral("cache-record")), qPrintable(update.error.message));
    VERIFY_INSTALLED(installGame(world.settings()));
    checkInstalledBuild(world, world.second);
    VERIFY_NOTHING_BESIDE(world, "update after a stop at cache-record");
}

void TestInstall::aCacheLeftWithoutItsRecordIsTakenOnlyWhenProvablyMine()
{
    // What an earlier Tavern left when it was killed while writing the
    // cache's record: S/cache holding only install-id.tavern-part, empty or
    // a beginning of the install's id. That is taken over; a part file with
    // other bytes, or anything else beside it, is not, and nothing in it is
    // changed.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const QString installId = readInstallState(world.game())->value().installId;
    QVERIFY(!installId.isEmpty());
    const QString cache = world.side() + QStringLiteral("/cache");
    const QString part = cache + QStringLiteral("/install-id.tavern-part");
    serveBuild(world.server, world.second);
    InstallSettings stopped = world.settings();
    stopped.checkpoint = [](QStringView name) { return stopAt(name, u"carried"); };

    const QList<QByteArray> refused{QByteArray("someone else's\n"), installId.toUtf8() + "\nmore", installId.toUtf8() + "x"};
    for (const QByteArray &bytes : refused) {
        QVERIFY(!installGame(stopped).ok());
        QVERIFY(writeFile(part, bytes));
        const InstallOutcome outcome = installGame(world.settings());
        QVERIFY2(!outcome.ok() && outcome.error.message.contains(cache), qPrintable(bytes));
        QCOMPARE(readFile(part), bytes);
        QVERIFY(QFile::remove(part));
        QVERIFY(QDir().rmdir(cache));
    }
    // The part file with a file of mine beside it.
    QVERIFY(!installGame(stopped).ok());
    QVERIFY(writeFile(part, installId.toUtf8().left(3)));
    QVERIFY(writeFile(cache + QStringLiteral("/notes.txt"), "mine"));
    QVERIFY(!installGame(world.settings()).ok());
    QCOMPARE(readFile(cache + QStringLiteral("/notes.txt")), QByteArray("mine"));
    QVERIFY(QFile::remove(cache + QStringLiteral("/notes.txt")));
    QVERIFY(QFile::remove(part));
    QVERIFY(QDir().rmdir(cache));

    // Empty, part of the id, the whole id without its record's name.
    const QList<QByteArray> taken{QByteArray(), installId.toUtf8().left(7), installId.toUtf8() + '\n'};
    for (const QByteArray &bytes : taken) {
        QVERIFY(!installGame(stopped).ok());
        QVERIFY(writeFile(part, bytes));
        VERIFY_INSTALLED(installGame(world.settings()));
        checkInstalledBuild(world, world.second);
        VERIFY_NOTHING_BESIDE(world, "a cache left without its record");
        // Back to the first build for the next case.
        serveBuild(world.server, world.first);
        VERIFY_INSTALLED(installGame(world.settings()));
        serveBuild(world.server, world.second);
    }
}

void TestInstall::theStagedTreeIsPrivateFromItsFirstEntry()
{
    // The staged tree holds links to the live files from
    // its first entries; while it is built it is closed to everyone but me,
    // and it takes the game directory's own access only at the switch.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    QVERIFY(::chmod(QFile::encodeName(world.game()).constData(), 0700) == 0);
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    QStringList seen;
    const QString next = world.side() + QStringLiteral("/next");
    settings.checkpoint = [&](QStringView name) -> Status {
        if (name == u"staged" || name == u"carried" || name == u"state-written")
            seen.append(QStringLiteral("%1 %2").arg(name).arg(modeOf(next), 0, 8));
        return {};
    };
    VERIFY_INSTALLED(installGame(settings));
    checkInstalledBuild(world, world.second);
    QCOMPARE(seen, (QStringList{QStringLiteral("staged 700"), QStringLiteral("carried 700"), QStringLiteral("state-written 700")}));
    QCOMPARE(modeOf(world.game()), 0700u);

    // A first install: private while staged, then the usual mode.
    World fresh;
    seen.clear();
    InstallSettings first = fresh.settings();
    const QString freshNext = fresh.side() + QStringLiteral("/next");
    first.checkpoint = [&](QStringView name) -> Status {
        if (name == u"staged")
            seen.append(QStringLiteral("%1 %2").arg(name).arg(modeOf(freshNext), 0, 8));
        return {};
    };
    VERIFY_INSTALLED(installGame(first));
    QCOMPARE(seen, QStringList{QStringLiteral("staged 700")});
    const mode_t mask = ::umask(0);
    ::umask(mask);
    QCOMPARE(modeOf(fresh.game()), quint32(0755 & ~mask));
}

namespace {

// The install state of `game` with `edit` applied to its JSON.
bool editState(const QString &game, const std::function<void(QJsonObject &)> &edit)
{
    const QString path = game + QStringLiteral("/.tavern/install.json");
    QJsonObject state = QJsonDocument::fromJson(readFile(path)).object();
    if (state.isEmpty())
        return false;
    edit(state);
    return writeFile(path, QJsonDocument(state).toJson(QJsonDocument::Compact));
}

void dropGameRows(QJsonObject &state)
{
    QJsonArray kept;
    for (const QJsonValue &row : state.value(QStringLiteral("files")).toArray())
        if (row.toArray().at(5).toString() != QLatin1String("blizzard"))
            kept.append(row);
    state.insert(QStringLiteral("files"), kept);
}

} // namespace

void TestInstall::aLegacyEmptySelectionIsSound()
{
    // A selection that matched nothing, recorded by a
    // Tavern from before "selectedFiles", is a sound install, whatever the
    // settings of the check are.
    World world;
    InstallSettings nothing = world.settings();
    nothing.only = {QStringLiteral("nothing/")};
    VERIFY_INSTALLED(installGame(nothing));
    QVERIFY(editState(world.game(), [](QJsonObject &state) { state.remove(QStringLiteral("selectedFiles")); }));
    for (const InstallSettings &settings : {nothing, world.settings()}) {
        VerifySettings check;
        check.install = settings;
        check.deep = true;
        check.repair = false;
        const VerifyOutcome checked = verifyGame(check);
        QVERIFY2(checked.ok(), qPrintable(checked.error.message));
        const QString first = checked.report->installProblems.isEmpty() ? QString() : checked.report->installProblems.front().message;
        QVERIFY2(checked.report->problems.isEmpty() && checked.report->installProblems.isEmpty(), qPrintable(first));
    }
}

void TestInstall::aStateThatLostItsRowsIsRepairedAsRecorded()
{
    // A partial install (--only) whose state lost the
    // rows of the game's files, checked and repaired with my current
    // settings (the whole game) while the patch service names a newer
    // build: the repair restores what the state records, its selection
    // and its build, not what the settings would choose now. With the
    // count of "selectedFiles", and in a state from before it.
    for (const bool legacy : {false, true}) {
        World world;
        InstallSettings partial = world.settings();
        partial.only = {QStringLiteral("Strings/")};
        VERIFY_INSTALLED(installGame(partial));
        const qsizetype rows = readInstallState(world.game())->value().files.size();
        QVERIFY(editState(world.game(), [legacy](QJsonObject &state) {
            dropGameRows(state);
            if (legacy)
                state.remove(QStringLiteral("selectedFiles"));
        }));
        serveBuild(world.server, world.second);
        VerifySettings check;
        check.install = world.settings();
        check.deep = true;
        check.repair = false;
        const VerifyOutcome checked = verifyGame(check);
        QVERIFY2(checked.ok(), qPrintable(checked.error.message));
        QVERIFY2(!checked.report->installProblems.isEmpty(), "a state without its rows was taken as sound");
        QCOMPARE(checked.report->version, world.first.versionsName);
        check.repair = true;
        const VerifyOutcome repaired = verifyGame(check);
        QVERIFY2(repaired.ok(), qPrintable(repaired.error.message));
        const auto state = readInstallState(world.game());
        QVERIFY2(state && state->has_value(), state ? "no state" : qPrintable(state.error().message));
        QCOMPARE((*state)->only, partial.only);
        QCOMPARE((*state)->version, world.first.versionsName);
        QCOMPARE((*state)->files.size(), rows);
        QVERIFY2(!QFileInfo::exists(world.game() + QStringLiteral("/Data")), "the repair installed files the selection leaves out");
        check.install = partial;
        check.repair = false;
        const VerifyOutcome after = verifyGame(check);
        QVERIFY(after.ok() && after.report->problems.isEmpty() && after.report->installProblems.isEmpty());
    }
}

void TestInstall::anOldStyleSwitchWithItsStagedTreeIsResumed()
{
    // A Tavern from before the
    // transaction record stopped between the two renames of its fallback
    // switch, which leaves the previous install in previous/ and the staged
    // tree, complete with its staging marker, in next/. The previous
    // install is moved back and the staged tree is the interrupted
    // transaction's: the update resumes from it, fetching nothing again.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    serveBuild(world.server, world.second);
    InstallSettings settings = world.settings();
    settings.withoutExchange = true;
    settings.checkpoint = [](QStringView name) { return stopAt(name, u"between-renames"); };
    QVERIFY(!installGame(settings).ok());
    QVERIFY(!QFileInfo::exists(world.game()));
    QVERIFY(QFileInfo(world.side() + QStringLiteral("/previous")).isDir());
    QVERIFY(QFileInfo(world.side() + QStringLiteral("/next/.tavern/staging.json")).isFile());
    QVERIFY(QFile::remove(world.side() + QStringLiteral("/transaction.json")));
    const Mark mark = markOf(world);
    const InstallOutcome outcome = installGame(world.settings());
    QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
    checkInstalledBuild(world, world.second);
    QCOMPARE(requestedSince(world, mark), QStringList());
    VERIFY_NOTHING_BESIDE(world, "after the resumed update");

    // A next/ that carries no staging marker is not taken for the
    // transaction's: the previous install is back, next/ is left and named.
    World other;
    VERIFY_INSTALLED(installGame(other.settings()));
    QVERIFY(QDir().mkpath(other.side()));
    QVERIFY(QDir().rename(other.game(), other.side() + QStringLiteral("/previous")));
    QVERIFY(writeFile(other.side() + QStringLiteral("/next/mine.txt"), "mine"));
    const InstallOutcome refused = installGame(other.settings());
    QVERIFY(!refused.ok());
    checkBlizzardFiles(other.game(), other.first);
    QCOMPARE(readFile(other.side() + QStringLiteral("/next/mine.txt")), QByteArray("mine"));
    QVERIFY2(refused.error.message.contains(other.side() + QStringLiteral("/next")), qPrintable(refused.error.message));
}

void TestInstall::verifyWithoutRepairChangesNothing()
{
    // Tavern verify --no-repair promises to change
    // nothing. With a saved login whose link in the game directory went
    // missing, it reports the link and does not put it back, and it does
    // not wait for the token lock another Tavern holds.
    World world;
    VERIFY_INSTALLED(installGame(world.settings()));
    const auto user = game::currentGameUser();
    QVERIFY(user.ok());
    auto token = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-VERIFY");
    QVERIFY(token.ok());
    const auto encrypted = game::encryptToken(token.value(), user.value().name());
    QVERIFY(encrypted.ok());
    QVERIFY(game::storeToken(world.game(), encrypted->bytes(), user.value().name()).ok());
    const QString link = world.game() + QStringLiteral("/token");
    QVERIFY(QFile::remove(link));
    const QString games = QFileInfo(world.game()).absolutePath();
    const QStringList before = snapshotOf(games);
    // Another Tavern holds the token lock.
    const int held = ::open(QFile::encodeName(games).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    QVERIFY(held >= 0 && ::flock(held, LOCK_EX) == 0);
    const auto release = qScopeGuard([held] { ::close(held); });
    QProcess process;
    process.start(QStringLiteral(TAVERN_BINARY), cliArguments(world, QStringLiteral("verify")) << QStringLiteral("--no-repair") << QStringLiteral("--json"));
    QVERIFY(process.waitForStarted(10000));
    const bool finished = process.waitForFinished(20000);
    if (!finished) {
        process.kill();
        process.waitForFinished(5000);
    }
    QVERIFY2(finished, "verify --no-repair waited for the token lock");
    const QString out = QString::fromUtf8(process.readAllStandardOutput() + process.readAllStandardError());
    QVERIFY2(!QFileInfo(link).isSymLink(), "verify --no-repair put the token link back");
    QCOMPARE(snapshotOf(games), before);
    QVERIFY2(out.contains(QStringLiteral("token")), qPrintable(out));
    QCOMPARE(process.exitCode(), 1);
}

namespace {

// A game directory with a state of its own and nothing else:
// `count` files of `size` bytes under Data/. Small files hold real bytes and
// their real MD5. Sparse ones are holes, read as zeros at memory speed, so
// gigabytes cost no disk yet take seconds to hash; their recorded MD5 is
// not theirs, which only a check allowed to finish would notice.
void makeCheckTree(const QString &game, int count, qint64 size, bool sparse)
{
    InstallState state;
    state.generation = 1;
    state.transaction = QStringLiteral("check-tree");
    state.product = QStringLiteral("hsb");
    state.region = QStringLiteral("eu");
    state.locale = QStringLiteral("enUS");
    state.version = QStringLiteral("1.0.0.100");
    state.buildId = 100;
    state.selectedFiles = count;
    QVERIFY(QDir().mkpath(game + QStringLiteral("/Data")));
    for (int i = 0; i < count; ++i) {
        const QString path = QStringLiteral("Data/file%1.bin").arg(i, 4, 10, QLatin1Char('0'));
        QFile file(game + u'/' + path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        Md5 md5{};
        if (sparse) {
            QVERIFY(file.resize(size));
        } else {
            const QByteArray bytes = QByteArray(size, char('a' + i % 26)) + QByteArray::number(i);
            QCOMPARE(file.write(bytes), qint64(bytes.size()));
            md5 = *md5FromHex(md5Hex(bytes));
        }
        file.close();
        const FileStat stat = statPath(file.fileName());
        state.files.append(StateFile{path, stat.size, md5, stat.mtimeNs, stat.mode, FileOrigin::Blizzard});
    }
    QVERIFY(writeInstallState(game, state).ok());
}

constexpr qint64 sparseFileBytes = qint64(2) << 30;

} // namespace

void TestInstall::aCheckReportsItsProgressAtABoundedRate()
{
    // A deep check of 3 000 files reports the files compared by size and
    // time, then the files and bytes read, each from 0 to its total and
    // never backwards, on the thread that called it, and not per file: at
    // most a start, an end and one a interval per phase.
    QTemporaryDir root;
    const QString game = root.filePath(QStringLiteral("games/hs"));
    constexpr int files = 3000;
    makeCheckTree(game, files, 4096, false);
    VerifySettings settings;
    settings.install.gameDir = game;
    settings.install.storeRoot = root.filePath(QStringLiteral("store"));
    settings.deep = true;
    settings.repair = false;
    QList<InstallEvent> check, hash;
    bool elsewhere = false;
    settings.install.onEvent = [&](const InstallEvent &event) {
        elsewhere = elsewhere || QThread::currentThread() != QCoreApplication::instance()->thread();
        if (event.tick && event.phase == InstallPhase::Check)
            check.append(event);
        if (event.tick && event.phase == InstallPhase::Hash)
            hash.append(event);
    };
    QElapsedTimer clock;
    clock.start();
    const VerifyOutcome outcome = verifyGame(settings);
    const qint64 took = clock.elapsed();
    QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
    QVERIFY(outcome.report->problems.isEmpty());
    QCOMPARE(outcome.report->hashed, qint64(files));
    QVERIFY(!elsewhere);
    QVERIFY(check.size() >= 2 && hash.size() >= 2);
    QCOMPARE(check.front().filesDone, 0);
    QCOMPARE(check.back().filesDone, qint64(files));
    QCOMPARE(hash.back().filesDone, qint64(files));
    QCOMPARE(hash.back().bytesDone, qint64(outcome.report->hashedBytes));
    for (const QList<InstallEvent> *phase : {&check, &hash})
        for (qsizetype i = 0; i < phase->size(); ++i) {
            const InstallEvent &event = phase->at(i);
            QCOMPARE(event.filesTotal, qint64(files));
            QVERIFY(event.filesDone <= event.filesTotal && event.bytesDone <= event.bytesTotal);
            if (i > 0)
                QVERIFY(event.filesDone >= phase->at(i - 1).filesDone && event.bytesDone >= phase->at(i - 1).bytesDone);
        }
    for (const InstallEvent &event : std::as_const(hash))
        QCOMPARE(event.bytesTotal, qint64(outcome.report->hashedBytes));
    const qint64 bound = 4 + took / settings.install.checkProgressIntervalMs + 2;
    QVERIFY2(check.size() + hash.size() <= bound,
             qPrintable(QStringLiteral("%1 ticks in %2 ms").arg(check.size() + hash.size()).arg(took)));
}

void TestInstall::aCheckStopsWhileItHashes()
{
    // A cancel that arrives while the bytes are read (here at the first
    // report with bytes done) stops the check at once: no report reaches
    // the end, the outcome says cancelled, and it took far less than
    // reading 16 GiB would.
    QTemporaryDir root;
    const QString game = root.filePath(QStringLiteral("games/hs"));
    makeCheckTree(game, 8, sparseFileBytes, true);
    CancelToken token;
    VerifySettings settings;
    settings.install.gameDir = game;
    settings.install.storeRoot = root.filePath(QStringLiteral("store"));
    settings.install.cancel = &token;
    settings.deep = true;
    settings.repair = false;
    QList<InstallEvent> hash;
    settings.install.onEvent = [&](const InstallEvent &event) {
        if (!event.tick || event.phase != InstallPhase::Hash)
            return;
        hash.append(event);
        if (event.bytesDone > 0)
            token.cancel();
    };
    QElapsedTimer clock;
    clock.start();
    const VerifyOutcome outcome = verifyGame(settings);
    const qint64 took = clock.elapsed();
    QVERIFY(!outcome.ok());
    QVERIFY(outcome.cancelled);
    QVERIFY(token.cancelled());
    QVERIFY(!hash.isEmpty() && hash.back().bytesDone > 0);
    for (const InstallEvent &event : std::as_const(hash))
        QVERIFY2(event.bytesDone < event.bytesTotal && event.filesDone < event.filesTotal, "the check was not stopped in the middle");
    QVERIFY2(took < 3000, qPrintable(QStringLiteral("the stop took %1 ms").arg(took)));
}

void TestInstall::ctrlCStopsADeepCheckWhileItHashes()
{
    // tavern verify --deep (which repairs, so it holds the lock) gets Ctrl+C
    // while it reads the files: it stops with 130 and the stop's object,
    // every line it printed is a whole JSON object, no progress line
    // reached the end, nothing in the directory changed and the lock is
    // gone. The servers are a closed port, so a stop that failed could not
    // reach Blizzard's.
    QTemporaryDir root;
    const QString game = root.filePath(QStringLiteral("games/hs"));
    makeCheckTree(game, 8, sparseFileBytes, true);
    const QStringList before = treeOf(game);
    const QByteArray stateBefore = readFile(statePath(game));
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    const QString home = root.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(home));
    environment.insert(QStringLiteral("HOME"), home);
    environment.insert(QStringLiteral("XDG_CONFIG_HOME"), home + QStringLiteral("/.config"));
    environment.insert(QStringLiteral("XDG_DATA_HOME"), home + QStringLiteral("/.local/share"));
    environment.insert(QStringLiteral("XDG_STATE_HOME"), home + QStringLiteral("/.local/state"));
    environment.insert(QStringLiteral("XDG_CACHE_HOME"), home + QStringLiteral("/.cache"));
    const QStringList arguments{QStringLiteral("verify"),     QStringLiteral("--game-dir"), game,
                                QStringLiteral("--store"),    root.filePath(QStringLiteral("store")),
                                QStringLiteral("--patch-url"), QStringLiteral("http://127.0.0.1:9/"),
                                QStringLiteral("--cdn-url"),  QStringLiteral("http://127.0.0.1:9/"),
                                QStringLiteral("--deep"),     QStringLiteral("--json")};
    const CommandRun stopped = runTavern(arguments, environment, [](const QString &line) {
        const QJsonObject object = QJsonDocument::fromJson(line.toUtf8()).object();
        return object.value(QLatin1String("phase")) == QLatin1String("hash") && object.value(QLatin1String("bytes")).toDouble() > 0;
    });
    QCOMPARE(stopped.crashed, false);
    QCOMPARE(stopped.exitCode, 130);
    bool whole = false;
    const QList<QJsonObject> lines = jsonLines(stopped.out, &whole);
    QVERIFY2(whole, qPrintable(stopped.out.join(u'\n')));
    bool hashing = false;
    for (const QJsonObject &line : lines) {
        QVERIFY(line.value(QLatin1String("event")) != QLatin1String("result"));
        if (line.value(QLatin1String("event")) == QLatin1String("progress") && line.value(QLatin1String("phase")) == QLatin1String("hash")) {
            hashing = true;
            QVERIFY(line.value(QLatin1String("bytes")).toDouble() < line.value(QLatin1String("bytesTotal")).toDouble());
        }
    }
    QVERIFY(hashing);
    const QList<QJsonObject> errors = jsonLines(stopped.err.split(u'\n', Qt::SkipEmptyParts), &whole);
    QVERIFY2(whole && errors.size() == 1, qPrintable(stopped.err));
    QCOMPARE(errors.front().value(QLatin1String("kind")).toString(), QStringLiteral("cancelled"));
    QCOMPARE(errors.front().value(QLatin1String("cancelled")).toBool(), true);
    QCOMPARE(treeOf(game), before);
    QCOMPARE(readFile(statePath(game)), stateBefore);
    QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("games/.hs.tavern"))));
}

namespace {

// Another directory put in the place of the staged tree S/next while an
// install runs, and the staged tree put back later, as someone with my
// rights could do: the foreign directory looks like a game tree (the
// directories Tavern writes into are there), so a write by path would land
// in it.
struct StagedSwap {
    QString next;
    QString aside;
    QString foreign;
    bool out = false;

    explicit StagedSwap(const World &world)
        : next(world.side() + QStringLiteral("/next")), aside(world.root.filePath(QStringLiteral("staged-aside"))),
          foreign(world.root.filePath(QStringLiteral("foreign")))
    {
        for (const QString &path : {QStringLiteral("notes.txt"), QStringLiteral("Bin/Hearthstone_Data/Plugins/keep.txt"),
                                    QStringLiteral("Bin/Hearthstone_Data/MonoBleedingEdge/etc/mono/keep.txt"),
                                    QStringLiteral("Data/OSX/keep.txt"), QStringLiteral(".tavern/keep.txt")})
            writeFile(foreign + u'/' + path, "mine: " + path.toUtf8());
        QFile::link(QStringLiteral("notes.txt"), foreign + QStringLiteral("/a-link"));
    }
    Status swapOut()
    {
        if (::rename(QFile::encodeName(next).constData(), QFile::encodeName(aside).constData()) != 0
            || ::rename(QFile::encodeName(foreign).constData(), QFile::encodeName(next).constData()) != 0)
            return makeError(ErrorKind::Io, QStringLiteral("cannot swap the staged tree out"));
        out = true;
        return {};
    }
    Status swapBack()
    {
        if (::rename(QFile::encodeName(next).constData(), QFile::encodeName(foreign).constData()) != 0
            || ::rename(QFile::encodeName(aside).constData(), QFile::encodeName(next).constData()) != 0)
            return makeError(ErrorKind::Io, QStringLiteral("cannot swap the staged tree back"));
        out = false;
        return {};
    }
    // Everything in the foreign directory, its own entry included.
    QStringList snapshot() const
    {
        const QString where = out ? next : foreign;
        struct stat status{};
        ::lstat(QFile::encodeName(where).constData(), &status);
        QStringList lines = snapshotOf(where);
        for (QString &line : lines)
            line.replace(where, QStringLiteral("<foreign>"));
        lines.prepend(QStringLiteral("<foreign> %1 %2.%3").arg(status.st_mode, 0, 8).arg(status.st_mtim.tv_sec).arg(status.st_mtim.tv_nsec));
        return lines;
    }
};

// A checkpoint that swaps the staged tree out at the first visit of `out`
// and back at the first visit of `back` (never when `back` is empty).
std::function<Status(QStringView)> swapping(StagedSwap &swap, QStringView out, QStringView back, QStringList &passed)
{
    return [&swap, &passed, out = out.toString(), back = back.toString()](QStringView name) -> Status {
        passed.append(name.toString());
        if (name == out && !swap.out && !passed.contains(QStringLiteral("swapped"))) {
            if (const Status done = swap.swapOut(); !done)
                return done;
            passed.append(QStringLiteral("swapped"));
        }
        if (name == back && swap.out)
            return swap.swapBack();
        return {};
    };
}

} // namespace

void TestInstall::aStagedTreeSwappedAwayMidwayReceivesNothing()
{
    // While an install runs, its staged tree S/next is moved
    // aside and another directory of mine takes its name, and later the
    // staged tree is put back before the switch. No byte, link or directory
    // may land in my directory: everything goes into the tree the install
    // made, reached through the handle it holds. Swapped back, the install
    // finishes into its own tree; left swapped, the switch is refused in a
    // plain sentence and the next run resumes. Each case on this kernel and
    // with the walk by hand of a kernel without openat2.
    const auto restore = qScopeGuard([] { fs::testing::handWalkOnly = false; });
    for (const bool byHand : {false, true}) {
        fs::testing::handWalkOnly = byHand;
        const QString mode = byHand ? QStringLiteral("walk by hand: ") : QStringLiteral("openat2: ");
        // A first install: the player is downloaded and extracted, the
        // stand-ins, the icon, client.config, the token's link and the state
        // are made while my directory has the name.
        {
            World world;
            StagedSwap swap(world);
            const QStringList before = swap.snapshot();
            QStringList passed;
            InstallSettings settings = world.settings();
            settings.checkpoint = swapping(swap, u"staged", u"state-written", passed);
            VERIFY_INSTALLED(installGame(settings));
            QVERIFY2(passed.contains(QStringLiteral("swapped")) && passed.contains(QStringLiteral("player-downloaded")),
                     qPrintable(passed.join(u' ')));
            QCOMPARE(swap.snapshot(), before);
            checkInstalledBuild(world, world.first);
            VERIFY_NOTHING_BESIDE(world, mode + QStringLiteral("after a first install"));
        }
        // An update, swapped from the first object placed by the download
        // (the rest of the placing, the copies of the same content, the
        // carrying and the parts) and from the end of the staging.
        for (const QString &from : {QStringLiteral("placed"), QStringLiteral("staged")}) {
            World world;
            VERIFY_INSTALLED(installGame(world.settings()));
            serveBuild(world.server, world.second);
            StagedSwap swap(world);
            const QStringList before = swap.snapshot();
            QStringList passed;
            InstallSettings settings = world.settings();
            settings.checkpoint = swapping(swap, from, u"state-written", passed);
            VERIFY_INSTALLED(installGame(settings));
            QVERIFY2(passed.contains(QStringLiteral("swapped")), qPrintable(mode + from + u' ' + passed.join(u' ')));
            QCOMPARE(swap.snapshot(), before);
            checkInstalledBuild(world, world.second);
            VERIFY_NOTHING_BESIDE(world, mode + QStringLiteral("after an update swapped from ") + from);
        }
        // Left swapped: the switch is refused, my directory and the installed
        // game stay as they are; put back, the next run resumes and finishes.
        {
            World world;
            VERIFY_INSTALLED(installGame(world.settings()));
            serveBuild(world.server, world.second);
            StagedSwap swap(world);
            const QStringList before = swap.snapshot();
            QStringList passed;
            InstallSettings settings = world.settings();
            settings.checkpoint = swapping(swap, u"staged", {}, passed);
            const InstallOutcome refused = installGame(settings);
            QVERIFY2(!refused.ok(), qPrintable(mode + QStringLiteral("switched in with another directory as its staged tree")));
            QVERIFY2(refused.error.message.contains(swap.next) && refused.error.message.contains(QStringLiteral("no longer the tree this install staged")),
                     qPrintable(refused.error.message));
            QCOMPARE(swap.snapshot(), before);
            checkInstalledBuild(world, world.first);
            QVERIFY(swap.swapBack().ok());
            const InstallOutcome resumed = installGame(world.settings());
            VERIFY_INSTALLED(resumed);
            QVERIFY2(resumed.report->keptFromStaging > 0, "the resume did not reuse the staged tree");
            QCOMPARE(swap.snapshot(), before);
            checkInstalledBuild(world, world.second);
            VERIFY_NOTHING_BESIDE(world, mode + QStringLiteral("after the resume"));
        }
        // Resumed after a stop: the run that proves the staged tree its own
        // and goes on is swapped the same way.
        {
            World world;
            VERIFY_INSTALLED(installGame(world.settings()));
            serveBuild(world.server, world.second);
            InstallSettings stopped = world.settings();
            stopped.checkpoint = [](QStringView name) { return stopAt(name, u"fetched"); };
            QVERIFY(!installGame(stopped).ok());
            StagedSwap swap(world);
            const QStringList before = swap.snapshot();
            QStringList passed;
            InstallSettings settings = world.settings();
            settings.checkpoint = swapping(swap, u"staged", u"state-written", passed);
            const InstallOutcome resumed = installGame(settings);
            VERIFY_INSTALLED(resumed);
            QVERIFY2(passed.contains(QStringLiteral("swapped")) && resumed.report->keptFromStaging > 0, qPrintable(passed.join(u' ')));
            QCOMPARE(swap.snapshot(), before);
            checkInstalledBuild(world, world.second);
            VERIFY_NOTHING_BESIDE(world, mode + QStringLiteral("after a resume swapped midway"));
        }
    }
}

void TestInstall::benchmarkAFullInstallFromAWarmStore()
{
    // Not a check: the time of a whole install whose objects are all in the
    // store already, and of an update that links every unchanged file from
    // the installed tree, on a build of TAVERN_INSTALL_BENCH files (the
    // recorded build has 5 407 in 106 directories). Several runs each,
    // under TAVERN_INSTALL_BENCH_DIR (default: a temporary directory), so
    // two versions of the installer can be compared on the same disk.
    // Filling the store takes most of the time, so with thousands of files
    // QTEST_FUNCTION_TIMEOUT must be raised above QtTest's five minutes.
    const int count = qEnvironmentVariableIntValue("TAVERN_INSTALL_BENCH");
    if (count <= 0)
        QSKIP("set TAVERN_INSTALL_BENCH to the number of files to time an install");
    const int runs = std::max(1, qEnvironmentVariableIntValue("TAVERN_INSTALL_BENCH_RUNS"));
    QList<SyntheticFile> files = firstFiles();
    for (int i = 0; i < count; ++i)
        files.append({QByteArray("Data/OSX/bench/d") + QByteArray::number(i % 100) + "/f" + QByteArray::number(i) + ".unity3d",
                      randomBytes(2048 + (i % 7) * 1024, quint32(1000 + i))});
    QList<SyntheticFile> changed = files;
    changed.last().content = randomBytes(5000, 77);
    World world;
    world.first = makeBuild(files, QStringLiteral("1.0.0.100"), 100);
    world.second = makeBuild(changed, QStringLiteral("1.0.1.101"), 101, &world.first);
    const QString base = qEnvironmentVariable("TAVERN_INSTALL_BENCH_DIR", world.root.path());
    QList<qint64> firstTimes, updateTimes, firstCpu, updateCpu;
    // CPU time of this process (all its threads) in ms: the disk's waits and
    // other programs on the machine change it far less than the clock.
    const auto cpuMs = [] {
        struct rusage usage{};
        ::getrusage(RUSAGE_SELF, &usage);
        return qint64(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000 + (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1000;
    };
    for (int run = 0; run < runs; ++run) {
        const QString root = base + QStringLiteral("/run-%1").arg(run);
        QVERIFY(removeTree(root).ok());
        InstallSettings settings = world.settings();
        settings.gameDir = root + QStringLiteral("/games/hs");
        settings.storeRoot = root + QStringLiteral("/store");
        {
            auto store = ObjectStore::open(settings.storeRoot);
            QVERIFY(store);
            for (const SyntheticFile &file : std::as_const(files))
                if (selected(file))
                    QVERIFY(store->put(StoreArea::Content, md5Of(file.content), file.content).ok());
        }
        serveBuild(world.server, world.first);
        // With TAVERN_INSTALL_BENCH_STEPS: the CPU time from each line of
        // the installer to the next, to see which step costs what.
        QStringList steps;
        qint64 stepCpu = cpuMs();
        QString stepName = QStringLiteral("start");
        if (qEnvironmentVariableIsSet("TAVERN_INSTALL_BENCH_STEPS"))
            settings.onEvent = [&](const InstallEvent &event) {
                if (event.tick)
                    return;
                const qint64 now = cpuMs();
                steps.append(QStringLiteral("  %1 ms  %2").arg(now - stepCpu, 5).arg(stepName.left(70)));
                stepCpu = now;
                stepName = nameOf(event.phase) + u' ' + event.message;
            };
        QElapsedTimer clock;
        clock.start();
        qint64 cpu = cpuMs();
        const InstallOutcome first = installGame(settings);
        firstTimes.append(clock.elapsed());
        firstCpu.append(cpuMs() - cpu);
        VERIFY_INSTALLED(first);
        QCOMPARE(first.report->fetchedFiles, 0);
        serveBuild(world.server, world.second);
        clock.restart();
        cpu = cpuMs();
        const InstallOutcome update = installGame(settings);
        updateTimes.append(clock.elapsed());
        updateCpu.append(cpuMs() - cpu);
        if (!steps.isEmpty())
            qInfo().noquote() << QStringLiteral("bench steps of run %1 (first install, then the update):\n").arg(run) + steps.join(u'\n');
        VERIFY_INSTALLED(update);
        QVERIFY(update.report->linkedFromLive >= count);
        QVERIFY(removeTree(root).ok());
    }
    const auto line = [](const QList<qint64> &times) {
        QList<qint64> sorted = times;
        std::sort(sorted.begin(), sorted.end());
        QStringList all;
        for (const qint64 time : times)
            all.append(QString::number(time));
        return QStringLiteral("median %1 ms (runs: %2)").arg(sorted.at(sorted.size() / 2)).arg(all.join(u' '));
    };
    qInfo().noquote() << QStringLiteral("bench files=%1 first install from a warm store: %2").arg(files.size()).arg(line(firstTimes));
    qInfo().noquote() << QStringLiteral("bench files=%1 update linking the unchanged files: %2").arg(files.size()).arg(line(updateTimes));
    qInfo().noquote() << QStringLiteral("bench files=%1 CPU of the first install: %2").arg(files.size()).arg(line(firstCpu));
    qInfo().noquote() << QStringLiteral("bench files=%1 CPU of the update: %2").arg(files.size()).arg(line(updateCpu));
}

QTEST_GUILESS_MAIN(TestInstall)
#include "tst_install.moc"
