// SPDX-License-Identifier: GPL-3.0-or-later
// The Tavern folder (src/locations, task 70), checked from outside: the
// files on disk (every file's bytes, mode and link text before and after),
// the settings file, and the tavern command's own answers. Every test runs
// under a fake HOME with its own XDG directories in a temporary directory,
// so nothing of the user's is read or written; tokens are made up.

#include "canceltoken.h"
#include "foldercheck.h"
#include "foldermove.h"
#include "gameprofile.h"
#include "installlock.h"
#include "logincallback.h"
#include "places.h"
#include "resolver.h"
#include "savedlocations.h"
#include "space.h"
#include "syntheticbuild.h"
#include "testpackages.h"
#include "testserver.h"
#include "tokenfile.h"

#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include <csignal>
#include <map>

#include <sys/stat.h>
#include <unistd.h>

using namespace tavern;
using namespace tavern::locations;
using namespace tavern::test;

namespace {

constexpr char unityVersion[] = "6000.3.11f1";

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &bytes, QFile::Permissions permissions = {})
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(bytes) != bytes.size())
        return false;
    file.close();
    return permissions == QFile::Permissions() || QFile::setPermissions(path, permissions);
}

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
}

QJsonObject jsonOf(const QByteArray &bytes)
{
    return QJsonDocument::fromJson(bytes.trimmed()).object();
}

QString linkText(const QString &path)
{
    QByteArray text(4096, 0);
    const ssize_t length = ::readlink(QFile::encodeName(path).constData(), text.data(), std::size_t(text.size() - 1));
    text.truncate(length < 0 ? 0 : length);
    return QString::fromLocal8Bit(text);
}

// Every entry of a tree: its kind, permission bits, and bytes (MD5) or link
// text. Two trees are the same when their pictures are.
using Picture = std::map<QString, QString>;

Picture pictureOf(const QString &root)
{
    Picture picture;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        struct stat status{};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            continue;
        const QString relative = path.mid(root.size() + 1);
        const QString mode = QString::number(status.st_mode & 07777, 8);
        if (S_ISLNK(status.st_mode))
            picture[relative] = QStringLiteral("link %1").arg(linkText(path));
        else if (S_ISDIR(status.st_mode))
            picture[relative] = QStringLiteral("dir %1").arg(mode);
        else
            picture[relative] = QStringLiteral("file %1 %2").arg(mode, QString::fromLatin1(QCryptographicHash::hash(readFile(path), QCryptographicHash::Md5).toHex()));
    }
    return picture;
}

QString describe(const Picture &a, const Picture &b)
{
    QStringList lines;
    for (const auto &[path, what] : a)
        if (b.find(path) == b.end() || b.at(path) != what)
            lines << QStringLiteral("- %1 %2").arg(path, what);
    for (const auto &[path, what] : b)
        if (a.find(path) == a.end() || a.at(path) != what)
            lines << QStringLiteral("+ %1 %2").arg(path, what);
    return lines.join(u'\n');
}

// A fake user: HOME and the four XDG directories inside one temporary
// directory, set for this process (the in-process checks) and handed to
// every tavern command the test starts.
struct FakeUser {
    QTemporaryDir root;
    QHash<QByteArray, QByteArray> saved;

    explicit FakeUser(const QString &base = {}) : root(base.isEmpty() ? QDir::tempPath() + "/tavern-locations-XXXXXX" : base + "/tavern-locations-XXXXXX")
    {
        if (!root.isValid())
            qFatal("no temporary directory");
        for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TAVERN_CRASH_AT"})
            saved.insert(name, qgetenv(name));
        QDir().mkpath(home());
        set(home(), config(), data(), cache(), state());
    }
    ~FakeUser()
    {
        for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
            if (it.value().isNull())
                qunsetenv(it.key().constData());
            else
                qputenv(it.key().constData(), it.value());
        }
        // A test may leave a read-only folder behind.
        QDirIterator it(root.path(), QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext())
            QFile::setPermissions(it.next(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    void set(const QString &h, const QString &c, const QString &d, const QString &k, const QString &s)
    {
        qputenv("HOME", QFile::encodeName(h));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(c));
        qputenv("XDG_DATA_HOME", QFile::encodeName(d));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(k));
        qputenv("XDG_STATE_HOME", QFile::encodeName(s));
        qunsetenv("TAVERN_CRASH_AT");
    }
    QString path(const QString &relative) const { return root.path() + QLatin1Char('/') + relative; }
    QString home() const { return path("home"); }
    QString config() const { return home() + "/.config"; }
    QString data() const { return home() + "/.local/share"; }
    QString cache() const { return home() + "/.cache"; }
    QString state() const { return home() + "/.local/state"; }
    QString settings() const { return config() + "/tavern/settings.json"; }
    QJsonObject settingsObject() const { return jsonOf(readFile(settings())); }

    QProcessEnvironment environment(const QString &crashAt = {}) const
    {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"})
            environment.insert(QLatin1String(name), qEnvironmentVariable(name));
        environment.remove(QStringLiteral("TAVERN_CRASH_AT"));
        if (!crashAt.isEmpty())
            environment.insert(QStringLiteral("TAVERN_CRASH_AT"), crashAt);
        environment.remove(QStringLiteral("DISPLAY"));
        environment.remove(QStringLiteral("WAYLAND_DISPLAY"));
        environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        return environment;
    }
};

struct Run {
    int exitCode = -1;
    bool killed = false;
    QByteArray out;
    QByteArray err;
    // The result: the last line of standard output, or the error.
    QJsonObject json() const { return jsonOf(exitCode == 0 ? lastLine(out) : err); }
    static QByteArray lastLine(const QByteArray &text)
    {
        const QList<QByteArray> lines = text.trimmed().split('\n');
        return lines.isEmpty() ? QByteArray() : lines.last();
    }
};

// The tavern command, with the local server answering from this thread's
// event loop while it runs.
Run tavernRun(const FakeUser &user, const QStringList &arguments, const QString &crashAt = {})
{
    QProcess process;
    process.setProcessEnvironment(user.environment(crashAt));
    process.start(QStringLiteral(TAVERN_BINARY), arguments);
    Run run;
    if (!process.waitForStarted(10000))
        return run;
    QElapsedTimer clock;
    clock.start();
    while (process.state() != QProcess::NotRunning && clock.elapsed() < 120000)
        QTest::qWait(10);
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(5000);
    }
    run.out = process.readAllStandardOutput();
    run.err = process.readAllStandardError();
    run.killed = process.exitStatus() == QProcess::CrashExit;
    run.exitCode = run.killed ? -1 : process.exitCode();
    return run;
}

// A Tavern folder as one looks after an install and a login, small: the
// marker, the game with its state and the token's link, the saved login
// (made-up bytes) beside it, the side directory with a staged tree an
// install left, the game's home and the store.
void makeFolder(const QString &folder, bool sideDirectory = true)
{
    QVERIFY(QDir().mkpath(folder));
    QCOMPARE(writeMarker(folder), QString());
    QVERIFY(writeFile(folder + "/hearthstone/.tavern/install.json", R"({"version": "1.0.0.100", "buildId": 100})"));
    QVERIFY(writeFile(folder + "/hearthstone/Data/cards0.unity3d", randomBytes(300000, 1)));
    QVERIFY(writeFile(folder + "/hearthstone/Data/cards1.unity3d", randomBytes(70000, 2)));
    QVERIFY(writeFile(folder + "/hearthstone/Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", QFile::ReadOwner | QFile::ReadGroup | QFile::ReadOther));
    QVERIFY(::symlink("../.hearthstone.tavern-token", QFile::encodeName(folder + "/hearthstone/token").constData()) == 0);
    QVERIFY(writeFile(folder + "/.hearthstone.tavern-token", "MADE-UP-TOKEN-BYTES", QFile::ReadOwner | QFile::WriteOwner));
    if (sideDirectory)
        QVERIFY(writeFile(folder + "/.hearthstone.tavern/next/Data/partial.bin", randomBytes(5000, 3)));
    QVERIFY(writeFile(folder + "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt", "graphicsquality=0\n"));
    QVERIFY(writeFile(folder + "/store/tavern-store.json", R"({"format": 1})"));
    QVERIFY(writeFile(folder + "/store/config/ab/cd/abcd", randomBytes(900, 4)));
}

// The game files of a synthetic build the installer can make launchable,
// as tests/realbackend's.
QList<SyntheticFile> gameFiles(const QString &standIns, quint32 seed)
{
    const auto covered = coveredImport(standIns);
    if (!covered)
        qFatal("the built stand-ins export nothing");
    return {
        {"Hearthstone.app/Contents/Resources/Data/globalgamemanagers", serializedFile(unityVersion, 3000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll", managedAssembly({*covered}, 20000)},
        {"Hearthstone.app/Contents/Resources/PlayerIcon.icns", icnsWith(QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray(300, 'p'))},
        {"Data/OSX/cards0.unity3d", randomBytes(400000, seed)},
        {"Data/OSX/cards1.unity3d", randomBytes(70000, seed + 1)},
        {"Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", {"OSX", "enUS", "Production"}, true},
    };
}

QString standInsDir()
{
    static const QString dir = [] {
        const QString found = builtStandIns();
        if (found.isEmpty())
            qFatal("no built stand-ins: run bin/build (it makes <build>/stubs) or set TAVERN_STUBS_DIR");
        return found;
    }();
    return dir;
}

// Moves every entry of a listing that is not in `before`.
QStringList newEntries(const QString &directory, const QStringList &before)
{
    QStringList found;
    for (const QString &name : QDir(directory).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        if (!before.contains(name))
            found << name;
    return found;
}

QStringList everythingUnder(const QString &directory)
{
    QStringList all;
    QDirIterator it(directory, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext())
        all << it.next().mid(directory.size() + 1);
    all.sort();
    return all;
}

// A disk this machine does not have, for the probe and the free space.
ProbeResult noLinks(const QString &)
{
    return ProbeResult{Finding::NoHardLinks, QStringLiteral("link: Operation not permitted"), false};
}
ProbeResult noSymlinks(const QString &)
{
    return ProbeResult{Finding::NoSymlinks, QStringLiteral("symlink: Operation not permitted"), false};
}

} // namespace

class LocationsTests : public QObject {
    Q_OBJECT

private slots:
    // ---- criterion 5: nothing chosen, nothing silently defaulted ----------------------

    void aCommandRefusesUntilAFolderIsChosen_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("install") << QStringList{"install", "--dry-run"};
        QTest::newRow("verify") << QStringList{"verify", "--no-repair"};
        QTest::newRow("status") << QStringList{"status", "--offline"};
        QTest::newRow("launch") << QStringList{"launch", "--check"};
        QTest::newRow("logout") << QStringList{"logout"};
        QTest::newRow("store") << QStringList{"store", "status"};
    }

    void aCommandRefusesUntilAFolderIsChosen()
    {
        QFETCH(QStringList, arguments);
        FakeUser user;
        const Run run = tavernRun(user, arguments + QStringList{"--json"});
        QCOMPARE(run.exitCode, 1);
        QVERIFY(run.out.isEmpty());
        const QJsonObject error = jsonOf(run.err);
        QCOMPARE(error.value("kind").toString(), QString("no-folder"));
        QVERIFY2(error.value("error").toString().contains("tavern folder --set DIR"), run.err.constData());
        QVERIFY2(error.value("error").toString().contains("--folder DIR"), run.err.constData());
        // Nothing was made anywhere.
        QCOMPARE(everythingUnder(user.home()), QStringList());
        const Run text = tavernRun(user, arguments);
        QCOMPARE(text.exitCode, 1);
        QVERIFY2(text.err.startsWith("tavern: Tavern does not know yet where to keep the game"), text.err.constData());
    }

    void everyCommandUsesTheChosenFolder()
    {
        FakeUser user;
        const QString folder = user.path("games/tavern");
        Run run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), folder);
        QVERIFY(QFileInfo(folder + "/" + markerName).isFile());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), folder);
        // The settings directory holds the settings file and nothing else.
        QCOMPARE(everythingUnder(user.config()), (QStringList{"tavern", "tavern/settings.json"}));
        QCOMPARE(QFileInfo(user.settings()).permissions() & (QFile::ReadOther | QFile::ReadGroup), QFile::Permissions());

        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        const QJsonObject places = run.json().value("places").toObject();
        QCOMPARE(places.value("gameDir").toString(), folder + "/hearthstone");
        QCOMPARE(places.value("gameHome").toString(), folder + "/game-home");
        QCOMPARE(places.value("store").toString(), folder + "/store");

        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), folder + "/hearthstone");
        // --game-dir still wins, and --folder names another folder for one run.
        run = tavernRun(user, {"status", "--offline", "--json", "--game-dir", user.path("elsewhere/hs")});
        QCOMPARE(run.json().value("gameDir").toString(), user.path("elsewhere/hs"));
        run = tavernRun(user, {"status", "--offline", "--json", "--folder", user.path("other")});
        QCOMPARE(run.json().value("gameDir").toString(), user.path("other/hearthstone"));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), folder);
        // --settings names another settings file.
        QVERIFY(writeFile(user.path("alt.json"), QJsonDocument(QJsonObject{{"tavernFolder", user.path("alt")}}).toJson()));
        run = tavernRun(user, {"status", "--offline", "--json", "--settings", user.path("alt.json")});
        QCOMPARE(run.json().value("gameDir").toString(), user.path("alt/hearthstone"));
        run = tavernRun(user, {"store", "status", "--json"});
        QVERIFY2(run.exitCode == 0 || run.err.contains((folder + "/store").toUtf8()), run.err.constData());
        // A second choice of another folder is a move, not a choice.
        run = tavernRun(user, {"folder", "--set", user.path("second"), "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("already-chosen"));
        QVERIFY(!QFileInfo::exists(user.path("second")));
    }

    // ---- criterion 3: every refusal, with its sentence -----------------------------------

    void everyRefusalHasItsKind_data()
    {
        QTest::addColumn<QString>("setup");
        QTest::addColumn<QString>("expected");
        QTest::newRow("not absolute") << "relative" << "not-absolute";
        QTest::newRow("root") << "root" << "root";
        QTest::newRow("home") << "home" << "home";
        QTest::newRow("holds home") << "contains-home" << "contains-home";
        QTest::newRow("through a link") << "link" << "through-link";
        QTest::newRow("inside the game") << "inside-game" << "inside-game";
        QTest::newRow("inside the game's home") << "inside-home" << "inside-game";
        QTest::newRow("inside the store") << "inside-store" << "inside-store";
        QTest::newRow("a file") << "file" << "not-a-directory";
        QTest::newRow("someone's files") << "foreign" << "foreign";
        QTest::newRow("read-only folder") << "read-only" << "not-writable";
        QTest::newRow("read-only parent") << "read-only-parent" << "not-writable";
        QTest::newRow("no hard links") << "no-links" << "no-hard-links";
        QTest::newRow("no symbolic links") << "no-symlinks" << "no-symlinks";
        QTest::newRow("no room for the game") << "full" << "no-room";
        QTest::newRow("no room for the download") << "nearly-full" << "little-room";
    }

    void everyRefusalHasItsKind()
    {
        QFETCH(QString, setup);
        QFETCH(QString, expected);
        FakeUser user;
        // An earlier install, whose places a new folder may not lie in.
        const Places legacy = legacyPlaces();
        QVERIFY(writeFile(legacy.gameDirectory + "/.tavern/install.json", R"({"version": "1.0.0.100"})"));
        QVERIFY(writeFile(legacy.gameHome + "/Library/x", "x"));
        QVERIFY(writeFile(legacy.store + "/tavern-store.json", "{}"));
        CheckContext context;
        context.protectedPlaces = {legacy};
        QString path;
        if (setup == "relative") {
            path = "games/tavern";
        } else if (setup == "root") {
            path = "/";
        } else if (setup == "home") {
            path = user.home();
        } else if (setup == "contains-home") {
            path = QFileInfo(user.home()).absolutePath();
        } else if (setup == "link") {
            QVERIFY(QDir().mkpath(user.path("elsewhere")));
            QVERIFY(::symlink(QFile::encodeName(user.path("elsewhere")).constData(), QFile::encodeName(user.home() + "/Games").constData()) == 0);
            path = user.home() + "/Games/Tavern";
        } else if (setup == "inside-game") {
            path = legacy.gameDirectory + "/Data";
        } else if (setup == "inside-home") {
            path = legacy.gameHome + "/folder";
        } else if (setup == "inside-store") {
            path = legacy.store + "/folder";
        } else if (setup == "file") {
            path = user.home() + "/notes";
            QVERIFY(writeFile(path, "mine"));
        } else if (setup == "foreign") {
            path = user.home() + "/Documents";
            QVERIFY(writeFile(path + "/letter.txt", "mine"));
        } else if (setup == "read-only") {
            path = user.home() + "/locked";
            QVERIFY(QDir().mkpath(path));
            QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::ExeOwner));
        } else if (setup == "read-only-parent") {
            QVERIFY(QDir().mkpath(user.home() + "/locked"));
            QVERIFY(QFile::setPermissions(user.home() + "/locked", QFile::ReadOwner | QFile::ExeOwner));
            path = user.home() + "/locked/Tavern";
        } else if (setup == "no-links") {
            path = user.home() + "/Tavern";
            context.probe = noLinks;
        } else if (setup == "no-symlinks") {
            path = user.home() + "/Tavern";
            context.probe = noSymlinks;
        } else if (setup == "full") {
            path = user.home() + "/Tavern";
            context.freeSpace = [](const QString &) { return qint64(2'000'000'000); };
        } else if (setup == "nearly-full") {
            path = user.home() + "/Tavern";
            context.freeSpace = [](const QString &) { return gameBytes + 100'000'000; };
        }
        const QStringList before = everythingUnder(user.root.path());
        const FolderCheck check = checkFolder(path, context);
        const QString found = nameOf(check.refusal != Finding::None ? check.refusal : check.warning);
        QCOMPARE(found, expected);
        // Nothing was created by the check: the probe went again.
        QCOMPARE(everythingUnder(user.root.path()), before);
        const QString sentence = sentenceOf(check.ok() ? check.warning : check.refusal, shownPath(check.asked), shownPath(check.real));
        QVERIFY(!sentence.isEmpty());
        if (setup == "link") {
            QCOMPARE(check.real, user.path("elsewhere/Tavern"));
            QVERIFY2(sentence.contains(user.path("elsewhere/Tavern")), qPrintable(sentence));
        }
        if (setup == "home")
            QVERIFY2(sentence.startsWith("~ is your home folder"), qPrintable(sentence));
        if (setup == "read-only" || setup == "read-only-parent")
            QVERIFY2(check.detail.contains("Permission denied"), qPrintable(check.detail));
        if (setup == "full") {
            QCOMPARE(check.freeBytes, qint64(2'000'000'000));
            QCOMPARE(check.neededBytes, gameBytes);
        }
        if (setup == "nearly-full") {
            QVERIFY(check.ok());
            QCOMPARE(check.downloadBytes, downloadBytes);
        }
        // The same refusal through `tavern folder --set` (the probe and
        // the free space are the real ones there, so only where the disk
        // does not decide).
        if (setup != "no-links" && setup != "no-symlinks" && setup != "full" && setup != "nearly-full") {
            const Run run = tavernRun(user, {"folder", "--set", path, "--json"});
            QCOMPARE(run.exitCode, 1);
            QCOMPARE(jsonOf(run.err).value("kind").toString(), expected);
            QVERIFY(!QFileInfo::exists(user.settings()));
        }
    }

    void aWarningIsThePersonsToAccept()
    {
        FakeUser user;
        CheckContext context;
        context.freeSpace = [](const QString &) { return gameBytes + 100'000'000; };
        const QString folder = user.home() + "/Tavern";
        ChoiceOutcome refused = chooseFolder(user.settings(), folder, false, {}, context);
        QVERIFY(!refused.ok);
        QCOMPARE(refused.kind, QString("little-room"));
        QVERIFY(!QFileInfo::exists(folder));
        const ChoiceOutcome accepted = chooseFolder(user.settings(), folder, true, {}, context);
        QVERIFY2(accepted.ok, qPrintable(accepted.error));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), folder);
    }

    void theRealProbeLeavesNothingBehind()
    {
        FakeUser user;
        for (const QString &base : {user.home(), QStringLiteral("/dev/shm")}) {
            const QStringList before = QDir(base).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
            const ProbeResult probed = probeFileSystem(base);
            QCOMPARE(probed.refusal, Finding::None);
            // tmpfs can exchange two directories in one step.
            QVERIFY(probed.exchange);
            QCOMPARE(QDir(base).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), before);
        }
        // An empty folder and a Tavern folder are fine; a folder that is
        // not there yet too.
        CheckContext context;
        QVERIFY(QDir().mkpath(user.home() + "/empty"));
        QVERIFY(checkFolder(user.home() + "/empty", context).ok());
        QVERIFY(checkFolder(user.home() + "/not/there/yet", context).ok());
        // Only Tavern's own names, as an earlier run of the game leaves.
        QVERIFY(writeFile(user.home() + "/played/game-home/Library/x", "x"));
        QVERIFY(checkFolder(user.home() + "/played", context).ok());
        makeFolder(user.home() + "/kept");
        const FolderCheck kept = checkFolder(user.home() + "/kept", context);
        QVERIFY(kept.ok());
        QVERIFY(kept.tavernFolder);
        QVERIFY(kept.holdsGame);
        QCOMPARE(kept.neededBytes, qint64(0));
        QVERIFY(!QFileInfo::exists(user.home() + "/not"));
    }

    // The numbers the first run shows are the recorded build's (space.h).
    void theRoomNeededIsTheRecordedBuilds()
    {
        QProcess plan;
        plan.start(QStringLiteral(TAVERN_BINARY), {"plan", "--region", "eu", "--locale", "enUS", "--fixtures",
                                                    QStringLiteral(TAVERN_SOURCE_ROOT "/fixtures/ngdp/37.0.2.256589.255790-eu"), "--json"});
        QVERIFY(plan.waitForFinished(60000));
        QCOMPARE(plan.exitCode(), 0);
        const QJsonObject object = QJsonDocument::fromJson(plan.readAllStandardOutput()).object();
        QCOMPARE(qint64(object.value("totals").toObject().value("bytes").toDouble()), gameFilesBytes);
        QList<qint64> sizes;
        for (const QJsonValue file : object.value("files").toArray())
            sizes.append(qint64(file.toObject().value("size").toDouble()));
        std::sort(sizes.begin(), sizes.end(), std::greater<>());
        qint64 largest = 0;
        for (qsizetype i = 0; i < 8 && i < sizes.size(); ++i)
            largest += sizes.at(i);
        QCOMPARE(storeShareBytes, largest);
        // The Unity player beside it, when the reference copy is here.
        const QString player = QStringLiteral(TAVERN_SOURCE_ROOT "/reference/unity-player/6000.3.11f1");
        if (QFileInfo(player).isDir())
            QCOMPARE(treeBytes(player), playerBytes);
        QVERIFY(gameBytes + downloadBytes > 13'500'000'000 && gameBytes + downloadBytes < 14'500'000'000);
    }

    // ---- criterion 4: an earlier install is kept --------------------------------------------

    void anEarlierInstallIsFoundAndKept()
    {
        FakeUser user;
        const Places legacy = legacyPlaces();
        const QString folder = defaultFolder();
        makeFolder(user.path("seed"));
        // The layout before task 70: game and home in the data directory,
        // the store in the cache.
        QVERIFY(QDir().mkpath(folder));
        for (const char *name : {"hearthstone", "game-home", ".hearthstone.tavern-token"})
            QVERIFY(QFile::rename(user.path("seed/") + name, folder + "/" + name));
        QVERIFY(QDir().mkpath(QFileInfo(legacy.store).absolutePath()));
        QVERIFY(QFile::rename(user.path("seed/store"), legacy.store));
        const Picture game = pictureOf(folder);
        const Picture store = pictureOf(legacy.store);

        const FoundInstall found = findEarlierInstall();
        QVERIFY(found.game && found.home && found.store && found.token);
        QCOMPARE(found.version, QString("1.0.0.100"));
        QCOMPARE(found.folder, folder);
        Run run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 1);
        QVERIFY2(jsonOf(run.err).value("error").toString().contains("'tavern folder --set " + folder + "' keeps using it"), run.err.constData());
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("found").toObject().value("version").toString(), QString("1.0.0.100"));

        run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("keptEarlier").toBool(), true);
        // The game and the login are where they were, untouched; the store
        // came into the folder; nothing was downloaded (no server here).
        Picture after = pictureOf(folder);
        QCOMPARE(after.erase(QString(markerName)), std::size_t(1));
        for (auto it = after.begin(); it != after.end();)
            it = it->first.startsWith("store") ? after.erase(it) : std::next(it);
        QVERIFY2(after == game, qPrintable(describe(game, after)));
        QVERIFY2(pictureOf(folder + "/store") == store, qPrintable(describe(store, pictureOf(folder + "/store"))));
        QVERIFY(!QFileInfo::exists(legacy.store));
        const QJsonObject settings = user.settingsObject();
        QCOMPARE(settings.value("tavernFolder").toString(), folder);
        QVERIFY(!settings.contains("storeFrom"));
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), folder + "/hearthstone");
        // Asked once: the next look finds a chosen folder.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("chosen").toBool(), true);
        QVERIFY(!run.json().contains("found"));
    }

    void keepingAStoreAcrossDisksSurvivesKills_data()
    {
        QTest::addColumn<QString>("point");
        QTest::newRow("chosen") << "folder-chosen";
        QTest::newRow("copying") << "store-copying:2";
        QTest::newRow("moved in") << "store-moved";
    }

    void keepingAStoreAcrossDisksSurvivesKills()
    {
        QFETCH(QString, point);
        FakeUser user;
        // The cache on another file system than the data.
        QTemporaryDir cache(QStringLiteral("/dev/shm/tavern-cache-XXXXXX"));
        QVERIFY(cache.isValid());
        qputenv("XDG_CACHE_HOME", QFile::encodeName(cache.path()));
        const Places legacy = legacyPlaces();
        makeFolder(user.path("seed"));
        QVERIFY(QDir().mkpath(defaultFolder()));
        QVERIFY(QFile::rename(user.path("seed/hearthstone"), legacy.gameDirectory));
        QVERIFY(QDir().mkpath(QFileInfo(legacy.store).absolutePath()));
        QVERIFY(QProcess::execute("cp", {"-a", user.path("seed/store"), legacy.store}) == 0);
        const Picture store = pictureOf(legacy.store);
        Run run = tavernRun(user, {"folder", "--set", defaultFolder(), "--json"}, point);
        QVERIFY2(run.killed, run.err.constData());
        // Any next start finishes it.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), defaultFolder());
        QVERIFY2(pictureOf(defaultFolder() + "/store") == store, qPrintable(describe(store, pictureOf(defaultFolder() + "/store"))));
        QVERIFY(!QFileInfo::exists(legacy.store));
        QVERIFY(!QFileInfo::exists(defaultFolder() + "/store.tavern-incoming"));
        QVERIFY(!user.settingsObject().contains("storeFrom"));
    }

    void anOldSettingsFileKeepsWorking_data()
    {
        QTest::addColumn<QString>("shape");
        QTest::addColumn<QString>("source");
        // Its places make one folder: taken as that folder.
        QTest::newRow("a folder's places") << "fits" << "folder";
        // Only the game elsewhere, home and store at the old defaults: three
        // places, kept as they are.
        QTest::newRow("only the game elsewhere") << "game-only" << "custom";
        QTest::newRow("another name") << "renamed" << "custom";
        QTest::newRow("a folder with other files") << "crowded" << "custom";
    }

    void anOldSettingsFileKeepsWorking()
    {
        QFETCH(QString, shape);
        QFETCH(QString, source);
        FakeUser user;
        const QString games = user.path("games");
        QString game = games + "/hearthstone", home = games + "/game-home", store = games + "/store";
        QJsonObject locationsObject{{"gameDirectory", game}, {"gameHome", home}, {"store", store}};
        if (shape == "game-only") {
            locationsObject = QJsonObject{{"gameDirectory", game}};
            home = legacyPlaces().gameHome;
            store = legacyPlaces().store;
        } else if (shape == "renamed") {
            game = games + "/HS";
            locationsObject.insert("gameDirectory", game);
        } else if (shape == "crowded") {
            QVERIFY(writeFile(games + "/other-game/readme", "not Tavern's"));
        }
        QVERIFY(writeFile(game + "/.tavern/install.json", R"({"version": "1.0.0.100"})"));
        QVERIFY(writeFile(user.settings(), QJsonDocument(QJsonObject{{"format", 1}, {"region", "us"}, {"locations", locationsObject}}).toJson()));
        const Layout layout = resolve(Overrides{});
        QCOMPARE(layout.source == Source::Folder ? QString("folder") : layout.source == Source::Custom ? QString("custom") : QString("other"), source);
        QCOMPARE(layout.places.gameDirectory, game);
        QCOMPARE(layout.places.gameHome, home);
        QCOMPARE(layout.places.store, store);
        Run run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), game);
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("source").toString(), source);
        if (source == "folder") {
            QCOMPARE(layout.folder, games);
            QVERIFY(layout.derivedFromOldShape);
            // Written as the folder once chosen (the window does this at
            // its start); the other settings stay.
            const ChoiceOutcome kept = chooseFolder(user.settings(), games, true);
            QVERIFY2(kept.ok, qPrintable(kept.error));
            const QJsonObject settings = user.settingsObject();
            QCOMPARE(settings.value("tavernFolder").toString(), games);
            QCOMPARE(settings.value("region").toString(), QString("us"));
            QVERIFY(!settings.value("locations").toObject().contains("gameDirectory"));
            QCOMPARE(resolve(Overrides{}).places.gameDirectory, game);
        } else {
            // A move needs one folder first.
            run = tavernRun(user, {"folder", "--move", user.path("new"), "--json"});
            QCOMPARE(run.exitCode, 1);
            QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("custom-locations"));
        }
    }

    // ---- criterion 3: moving later ----------------------------------------------------------

    void aMoveTakesEverythingAlong_data()
    {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::addColumn<bool>("copies");
        QTest::addColumn<bool>("side");
        QTest::newRow("one file system") << "tmp" << "tmp" << false << true;
        // /dev/shm and /tmp are two tmpfs mounts on this machine.
        QTest::newRow("across file systems") << "shm" << "tmp" << true << true;
        QTest::newRow("into an empty folder") << "tmp" << "tmp-empty" << false << true;
        // No install left anything beside the game: nothing comes along
        // but what is there (the move's own lock leaves no side directory).
        QTest::newRow("one file system, nothing beside the game") << "tmp" << "tmp" << false << false;
        QTest::newRow("across file systems, nothing beside the game") << "shm" << "tmp" << true << false;
    }

    void aMoveTakesEverythingAlong()
    {
        QFETCH(QString, from);
        QFETCH(QString, to);
        QFETCH(bool, copies);
        QFETCH(bool, side);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = from == "shm" ? shm.path() + "/Tavern" : user.path("old/Tavern");
        const QString target = user.path("new/place/Tavern");
        if (to == "tmp-empty")
            QVERIFY(QDir().mkpath(target));
        makeFolder(source, side);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"});
        QCOMPARE(run.exitCode, 0);
        const QJsonObject result = run.json();
        QCOMPARE(result.value("copied").toBool(), copies);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        Picture after = pictureOf(target);
        // A copy's marker names the move; the side directory's lock is gone.
        if (copies)
            after[QString(markerName)] = before.at(QString(markerName));
        QVERIFY2(after == before, qPrintable(describe(before, after)));
        QVERIFY(!QFileInfo::exists(source));
        QVERIFY(!QFileInfo::exists(target + "/.hearthstone.tavern/lock"));
        QCOMPARE(QFileInfo::exists(target + "/.hearthstone.tavern"), side);
        // The login's link points at the moved login.
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("gameDir").toString(), target + "/hearthstone");
    }

    void aMoveIsRefusedWhileTheGameRuns()
    {
        FakeUser user;
        const QString source = user.path("Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        auto playing = launch::InstallLock::acquire(source + "/hearthstone", launch::LockPurpose::Play, "tavern launch");
        QVERIFY(playing.ok());
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("New");
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(!outcome.ok);
        QCOMPARE(outcome.kind, QString("game-running"));
        QVERIFY(!QFileInfo::exists(user.path("New")));
        QVERIFY(!user.settingsObject().contains("folderMove"));
        playing.value().release();
        auto installing = launch::InstallLock::acquire(source + "/hearthstone", launch::LockPurpose::Install, "tavern install");
        QVERIFY(installing.ok());
        QCOMPARE(moveFolder(request).kind, QString("install-running"));
    }

    void aMoveIsRefusedWhereItCannotGo_data()
    {
        QTest::addColumn<QString>("target");
        QTest::addColumn<QString>("kind");
        QTest::newRow("the same") << "same" << "same-as-current";
        QTest::newRow("inside") << "inside" << "inside-current";
        QTest::newRow("around") << "around" << "contains-current";
        QTest::newRow("not empty") << "full" << "not-empty";
        QTest::newRow("a Tavern folder") << "tavern" << "not-empty";
    }

    void aMoveIsRefusedWhereItCannotGo()
    {
        QFETCH(QString, target);
        QFETCH(QString, kind);
        FakeUser user;
        const QString source = user.path("games/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QString to = target == "same" ? source : target == "inside" ? source + "/sub" : target == "around" ? user.path("games") : user.path("other");
        if (target == "full")
            QVERIFY(writeFile(to + "/file", "x"));
        if (target == "tavern")
            makeFolder(to);
        const Picture before = pictureOf(source);
        const Run run = tavernRun(user, {"folder", "--move", to, "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), kind);
        QVERIFY(pictureOf(source) == before);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
    }

    void aCancelledMoveLeavesEverythingWhereItWas()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        CancelToken token;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("New");
        request.cancel = &token;
        int copiedFiles = 0;
        request.onProgress = [&](const MoveProgress &progress) {
            if (progress.stage == MoveProgress::Stage::Copying && ++copiedFiles == 3)
                token.cancel();
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(outcome.cancelled);
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(user.path("New")));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QVERIFY(!QFileInfo::exists(source + "/.hearthstone.tavern/lock"));
    }

    // A kill at every named point of the move: the next start of any
    // Tavern finds one complete folder named in the settings, nothing of the
    // other left, and the move can be made again.
    void aKilledMoveIsPutRightByTheNextStart_data()
    {
        QTest::addColumn<bool>("acrossDisks");
        QTest::addColumn<QString>("point");
        for (const char *point : {"move-recorded", "move-renamed", "move-switched", "move-done"})
            QTest::newRow(qPrintable(QString("rename, %1").arg(point))) << false << QString(point);
        for (const char *point : {"move-recorded", "move-copying:1", "move-copying:6", "move-copying:12", "move-compared", "move-marked",
                                  "move-switched", "move-removing:1", "move-removing:4", "move-done"})
            QTest::newRow(qPrintable(QString("copy, %1").arg(point))) << true << QString(point);
    }

    void aKilledMoveIsPutRightByTheNextStart()
    {
        QFETCH(bool, acrossDisks);
        QFETCH(QString, point);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = acrossDisks ? shm.path() + "/Tavern" : user.path("old/Tavern");
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, point);
        QVERIFY2(run.killed, qPrintable(QString("not killed at %1: %2 %3").arg(point, run.out, run.err)));
        // The next start, of any command.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        const QString now = run.json().value("folder").toString();
        QVERIFY2(now == source || now == target, qPrintable(now));
        const QString other = now == source ? target : source;
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), now);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        Picture after = pictureOf(now);
        if (now == target && acrossDisks)
            after[QString(markerName)] = before.at(QString(markerName));
        after.erase(".hearthstone.tavern/lock");
        QVERIFY2(after == before, qPrintable(point + ":\n" + describe(before, after)));
        QVERIFY2(!QFileInfo::exists(other), qPrintable(point + ": " + other + " is still there: " + everythingUnder(other).join(", ")));
        QVERIFY(!QFileInfo::exists(now + "/.hearthstone.tavern/lock"));
        // The login's link reads the saved login where the settings point.
        QCOMPARE(readFile(now + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        // And it moves (again, or back) without trouble.
        run = tavernRun(user, {"folder", "--move", other, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), other);
    }

    // ---- criterion 6: nothing outside the chosen folder ---------------------------------------

    void nothingLandsOutsideTheChosenFolder()
    {
        FakeUser user;
        TestServer server;
        QVERIFY(server.listen());
        const SyntheticBuild first = makeBuild(gameFiles(standInsDir(), 3), QStringLiteral("1.0.0.100"), 100);
        QList<SyntheticFile> changed = gameFiles(standInsDir(), 3);
        changed[4].content = randomBytes(90000, 40);
        changed.append({"Data/OSX/new.unity3d", randomBytes(60000, 41)});
        const SyntheticBuild second = makeBuild(changed, QStringLiteral("1.0.1.101"), 101, &first);
        serveBuild(server, first);
        QList<CpioItem> items = playerItems("G");
        for (CpioItem &item : items)
            if (item.name == "./Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config")
                item.data = "<?xml version=\"1.0\"?>\n<configuration>\n</configuration>\n";
        const QByteArray package = playerPackage(items);
        const QByteArray packagePath =
            "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-" + QByteArray(unityVersion) + ".pkg";
        server.route("/unity/editor/release/v1/releases?version=" + QByteArray(unityVersion),
                     Script{200, apiAnswer(QLatin1String(unityVersion), server.base().toString() + QString::fromLatin1(packagePath), package.size(),
                                           QCryptographicHash::hash(package, QCryptographicHash::Md5))});
        server.route(packagePath, Script{200, package});
        const QStringList network{"--patch-url", server.base().toString(), "--cdn-url", server.base().toString(), "--unity-api",
                                  server.base().toString(), "--stand-ins", standInsDir()};

        const QString parent = user.path("disk");
        QVERIFY(QDir().mkpath(parent));
        QVERIFY(writeFile(parent + "/already-here.txt", "the person's own"));
        const QStringList parentBefore = QDir(parent).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        const QString folder = parent + "/Tavern";

        // First run, headless.
        Run run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 0);
        // Install with no place named.
        run = tavernRun(user, QStringList{"install", "--json"} + network);
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(Run::lastLine(run.out).contains(("\"gameDir\":\"" + folder + "/hearthstone\"").toUtf8()), true);
        // A login with a made-up token, as the window's login saves it.
        auto userName = game::currentGameUser();
        auto token = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-FOLDER-TOKEN");
        QVERIFY(userName && token);
        auto profile = game::makeGameProfile(folder + "/hearthstone", folder + "/game-home", userName.value());
        QVERIFY(profile);
        QVERIFY(game::writeTokenFile(profile.value(), token.value()).ok());
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("tokenPresent").toBool(), true);
        // An update.
        serveBuild(server, second);
        run = tavernRun(user, QStringList{"install", "--json"} + network);
        QVERIFY2(run.exitCode == 0, run.err.constData());
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("version").toString(), QString("1.0.1.101"));
        QCOMPARE(run.json().value("tokenPresent").toBool(), true);
        run = tavernRun(user, {"verify", "--json", "--no-repair", "--stand-ins", standInsDir()});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        run = tavernRun(user, {"launch", "--check", "--json"});
        QVERIFY2(run.out.contains((folder + "/hearthstone").toUtf8()) || run.err.contains((folder + "/hearthstone").toUtf8()),
                 run.out + run.err);
        // A logout.
        run = tavernRun(user, {"logout", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("removed").toBool(), true);

        // Beside the folder: nothing new.
        QCOMPARE(newEntries(parent, parentBefore), QStringList{"Tavern"});
        // In the folder: only Tavern's own names; the side directory and its
        // lock are gone after the last command, the login after the logout.
        const QStringList top = QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QString &name : top)
            QVERIFY2(QStringList({".tavern-folder", "hearthstone", "game-home", "store"}).contains(name), qPrintable(name));
        QVERIFY(top.contains("hearthstone") && top.contains("store") && top.contains(".tavern-folder"));
        // Under the fake home: the settings file, and nothing else of
        // Tavern's in the data, cache or state directory.
        QCOMPARE(everythingUnder(user.config()), (QStringList{"tavern", "tavern/settings.json"}));
        QCOMPARE(everythingUnder(user.data()), QStringList());
        QCOMPARE(everythingUnder(user.cache()), QStringList());
        QCOMPARE(everythingUnder(user.state()), QStringList());
        qInfo().noquote() << "the folder holds:" << everythingUnder(folder).filter(QRegularExpression("^[^/]+(/[^/]+)?$")).join(", ");
        qInfo().noquote() << "the fake home holds:" << everythingUnder(user.home()).join(", ");
    }
};

QTEST_GUILESS_MAIN(LocationsTests)
#include "tst_locations.moc"
