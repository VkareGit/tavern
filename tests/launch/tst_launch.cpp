// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the launch area (src/launch). Offline and without the game: the
// "game" here is a shell script, so every behaviour of the process handle
// (exit codes, signals, stop with and without escalation, the process
// group, the environment) is checked against a program whose behaviour the
// test chooses. The real game is tests/launch/run's job.
//
// Where the reference install is present (reference/, not in git), the
// import reader is also compared with tools/list_native_imports.py's output
// (TAVERN_IMPORTS_JSON) and the ELF reader with the stand-in manifest
// (TAVERN_STUBS_DIR); without them those tests are skipped and say so.

#include "elfexports.h"
#include "gameend.h"
#include "gameprocess.h"
#include "gameprofile.h"
#include "installlock.h"
#include "launchcommands.h"
#include "launchspec.h"
#include "managedimports.h"
#include "processref.h"
#include "selftest.h"
#include "standins.h"
#include "monoconfig.h"
#include "clientconfig.h"
#include "logincallback.h"
#include "preflight.h"
#include "testpackages.h"
#include "tokenfile.h"
#include "tokenplace.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <csignal>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <dlfcn.h>
#include <fcntl.h>
#include <gnu/libc-version.h>
#include <sys/file.h>
#include <functional>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace tavern::launch::testing {
// src/launch/processref.cpp: called right before a group signal goes out.
extern std::function<void()> beforeGroupSignal;
// src/launch/selftest.cpp: called at named moments of moveDirectoryTree.
extern std::function<void(QStringView, const QString &)> moveCheckpoint;
} // namespace tavern::launch::testing

using namespace tavern;
using namespace tavern::launch;

namespace {

const QString sourceRoot = QStringLiteral(TAVERN_SOURCE_ROOT);

void writeFile(const QString &path, const QByteArray &bytes, QFile::Permissions permissions = {})
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    file.write(bytes);
    file.close();
    if (permissions)
        file.setPermissions(permissions);
}

QByteArray readAll(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

constexpr QFile::Permissions executable = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;

QByteArray currentUser()
{
    return game::currentGameUser().value().name().toUtf8();
}

game::GameProfile profileFor(const QString &gameDir, const QString &home, const char *user = "test-user")
{
    return game::makeGameProfile(gameDir, home, game::gameUserFrom(QByteArray(user), std::nullopt).value()).value();
}

// A fake game: Bin/Hearthstone.x86_64 is `script` under /bin/sh.
QString makeFakeGame(const QString &root, const QByteArray &script)
{
    const QString gameDir = root + QStringLiteral("/game");
    writeFile(gameDir + QStringLiteral("/Bin/Hearthstone.x86_64"), "#!/bin/sh\n" + script, executable);
    writeFile(gameDir + QStringLiteral("/Bin/Hearthstone_Data/app.info"), "Blizzard Entertainment\nHearthstone");
    return gameDir;
}

struct Run {
    std::optional<ExitReport> exit;
    std::optional<LaunchFailure> startFailure;
    qint64 pid = 0;
    qint64 startReturnedMs = -1;
};

// Starts `spec`, optionally calls stop(grace) `stopAfterMs` after the start,
// and waits (at most 20 s) for the end.
Run runProcess(const LaunchSpec &spec, int stopAfterMs = -1, std::chrono::milliseconds grace = std::chrono::milliseconds(2000),
               qint64 failedStartWithinMs = earlyExitMs)
{
    Run run;
    GameProcess process(spec);
    process.setEarlyExitMs(failedStartWithinMs);
    QEventLoop loop;
    QObject::connect(&process, &GameProcess::started, &loop, [&](qint64 pid) {
        run.pid = pid;
        if (stopAfterMs >= 0)
            QTimer::singleShot(stopAfterMs, &loop, [&process, grace] { process.stop(grace); });
    });
    QObject::connect(&process, &GameProcess::finished, &loop, [&](const ExitReport &report) {
        run.exit = report;
        loop.quit();
    });
    QObject::connect(&process, &GameProcess::failedToStart, &loop, [&](const LaunchFailure &failure) {
        run.startFailure = failure;
        loop.quit();
    });
    QTimer::singleShot(20000, &loop, &QEventLoop::quit);
    QElapsedTimer clock;
    clock.start();
    const LaunchStatus started = process.start();
    run.startReturnedMs = clock.elapsed();
    if (!started) {
        run.startFailure = started.failure();
        return run;
    }
    loop.exec();
    return run;
}

LaunchSpec fakeSpec(const QString &root, const QByteArray &script, const QStringList &gameArguments = {})
{
    const QString gameDir = makeFakeGame(root, script);
    QProcessEnvironment session;
    session.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    LaunchSettings settings;
    settings.gameArguments = gameArguments;
    auto spec = buildLaunchSpec(profileFor(gameDir, root + QStringLiteral("/home")), session, settings);
    if (!spec)
        qFatal("buildLaunchSpec failed: %s", qPrintable(spec.failure().message));
    auto prepared = prepareLaunch(*spec);
    if (!prepared)
        qFatal("prepareLaunch failed: %s", qPrintable(prepared.failure().message));
    return *spec;
}

// The C library this test runs with, wherever the system keeps it
// (/usr/lib on Arch, /lib/x86_64-linux-gnu on Debian and Ubuntu): the file
// that holds gnu_get_libc_version(3), as the loader names it (dladdr(3),
// https://man7.org/linux/man-pages/man3/dladdr.3.html).
QString cLibraryPath()
{
    Dl_info info{};
    if (::dladdr(reinterpret_cast<const void *>(&gnu_get_libc_version), &info) == 0 || !info.dli_fname)
        return {};
    return QFileInfo(QFile::decodeName(info.dli_fname)).canonicalFilePath();
}

// Running or stopped: a zombie (state Z in /proc/<pid>/stat, read here
// independently of src/launch) has ended. An orphan's zombie stays where
// process 1 does not collect it, as in a container whose first program is
// not an init (the check workflow's).
bool processExists(qint64 pid)
{
    if (::kill(static_cast<pid_t>(pid), 0) != 0)
        return false;
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    const QByteArray line = stat.open(QIODevice::ReadOnly) ? stat.readAll() : QByteArray();
    const qsizetype close = line.lastIndexOf(')');
    return close < 0 || close + 2 >= line.size() || line.at(close + 2) != 'Z';
}

} // namespace

class TestLaunch : public QObject {
    Q_OBJECT

private slots:
    // --- the command prefix -------------------------------------------
    void prefixSplitsWithoutAShell_data()
    {
        QTest::addColumn<QString>("prefix");
        QTest::addColumn<QStringList>("words");
        QTest::newRow("empty") << QString() << QStringList{};
        QTest::newRow("gamescope") << QStringLiteral("gamescope -f --") << QStringList{"gamescope", "-f", "--"};
        QTest::newRow("spaces and tabs") << QStringLiteral("  mangohud \t --dlsym  ") << QStringList{"mangohud", "--dlsym"};
        QTest::newRow("single quotes") << QStringLiteral("env 'A=b c' x") << QStringList{"env", "A=b c", "x"};
        QTest::newRow("double quotes") << QStringLiteral("a \"b 'c' d\"") << QStringList{"a", "b 'c' d"};
        QTest::newRow("backslash") << QStringLiteral("a b\\ c \\\"") << QStringList{"a", "b c", "\""};
        QTest::newRow("backslash in single quotes is literal") << QStringLiteral("'a\\b'") << QStringList{"a\\b"};
        QTest::newRow("empty quoted word") << QStringLiteral("a '' b") << QStringList{"a", "", "b"};
        // Nothing a shell would interpret means anything here.
        QTest::newRow("no expansion") << QStringLiteral("$HOME ~ *.so") << QStringList{"$HOME", "~", "*.so"};
        QTest::newRow("no operators") << QStringLiteral("a;b|c&&d >e") << QStringList{"a;b|c&&d", ">e"};
        QTest::newRow("no command substitution") << QStringLiteral("$(rm -rf x) `id`") << QStringList{"$(rm", "-rf", "x)", "`id`"};
    }
    void prefixSplitsWithoutAShell()
    {
        QFETCH(QString, prefix);
        QFETCH(QStringList, words);
        auto split = splitCommandPrefix(prefix);
        QVERIFY2(split.ok(), qPrintable(split.ok() ? QString() : split.failure().message));
        QCOMPARE(*split, words);
    }

    void prefixRefusesWhatItCannotSplit_data()
    {
        QTest::addColumn<QString>("prefix");
        QTest::newRow("unterminated single") << QStringLiteral("a 'b");
        QTest::newRow("unterminated double") << QStringLiteral("a \"b");
        QTest::newRow("trailing backslash") << QStringLiteral("a \\");
        QTest::newRow("newline") << QStringLiteral("a\nb");
        // Review N4: the same inside quotes and after a backslash.
        QTest::newRow("newline in double quotes") << QStringLiteral("a \"b\nc\"");
        QTest::newRow("NUL in single quotes") << QString(QStringLiteral("a 'b")) + QChar(0) + QStringLiteral("c'");
        QTest::newRow("newline after a backslash") << QStringLiteral("a \\\nb");
        QTest::newRow("escape character") << QStringLiteral("a \x1b[0m");
        QTest::newRow("DEL") << QStringLiteral("a \x7f");
    }
    void prefixRefusesWhatItCannotSplit()
    {
        QFETCH(QString, prefix);
        auto split = splitCommandPrefix(prefix);
        QVERIFY(!split.ok());
        QCOMPARE(split.failure().kind, LaunchError::InvalidSetting);
        QVERIFY(!split.failure().action.isEmpty());
    }

    // --- the launch description -----------------------------------------
    void specUsesTheGameEnvironmentAndExtras()
    {
        QTemporaryDir root;
        const QString gameDir = makeFakeGame(root.path(), "exit 0\n");
        QProcessEnvironment session;
        session.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
        session.insert(QStringLiteral("HOME"), QStringLiteral("/home/player"));
        session.insert(QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("/home/player/.config"));
        session.insert(QStringLiteral("USER"), QStringLiteral("player"));
        session.insert(QStringLiteral("DISPLAY"), QStringLiteral(":0"));
        LaunchSettings settings;
        settings.extraEnvironment = {QStringLiteral("MANGOHUD=1"), QStringLiteral("EMPTY="), QStringLiteral("WITH_EQUALS=a=b")};
        auto spec = buildLaunchSpec(profileFor(gameDir, root.path() + QStringLiteral("/home"), "token-user"), session, settings);
        QVERIFY(spec.ok());
        const QProcessEnvironment &env = spec->environment;
        QCOMPARE(env.value(QStringLiteral("HOME")), root.path() + QStringLiteral("/home"));
        QCOMPARE(env.value(QStringLiteral("XDG_CONFIG_HOME")), root.path() + QStringLiteral("/home/.config"));
        QCOMPARE(env.value(QStringLiteral("USER")), QStringLiteral("token-user"));
        QCOMPARE(env.value(QStringLiteral("DISPLAY")), QStringLiteral(":0"));
        QCOMPARE(env.value(QStringLiteral("MANGOHUD")), QStringLiteral("1"));
        QVERIFY(env.contains(QStringLiteral("EMPTY")));
        QCOMPARE(env.value(QStringLiteral("WITH_EQUALS")), QStringLiteral("a=b"));
        QCOMPARE(spec->workingDirectory, gameDir);
        QCOMPARE(spec->program, gameDir + QStringLiteral("/Bin/Hearthstone.x86_64"));
        QVERIFY(spec->arguments.isEmpty());
        QCOMPARE(spec->playerLog, root.path() + QStringLiteral("/home/.config/unity3d/Blizzard Entertainment/Hearthstone/Player.log"));
        QVERIFY(spec->outputLog.startsWith(root.path() + QStringLiteral("/home/.local/state/tavern/game-")));
    }

    void specRefusesBadExtras_data()
    {
        QTest::addColumn<QString>("entry");
        QTest::newRow("no equals") << QStringLiteral("JUSTANAME");
        QTest::newRow("bad name") << QStringLiteral("1A=b");
        QTest::newRow("empty name") << QStringLiteral("=b");
        for (const QString &name : managedVariables())
            QTest::newRow(qPrintable(name)) << name + QStringLiteral("=/home/player");
    }
    void specRefusesBadExtras()
    {
        QFETCH(QString, entry);
        QTemporaryDir root;
        const QString gameDir = makeFakeGame(root.path(), "exit 0\n");
        LaunchSettings settings;
        settings.extraEnvironment = {entry};
        auto spec = buildLaunchSpec(profileFor(gameDir, root.path() + QStringLiteral("/home")), QProcessEnvironment(), settings);
        QVERIFY(!spec.ok());
        QCOMPARE(spec.failure().kind, LaunchError::InvalidSetting);
    }

    void specRunsThePrefixFromThePath()
    {
        QTemporaryDir root;
        const QString gameDir = makeFakeGame(root.path(), "exit 0\n");
        writeFile(root.path() + QStringLiteral("/bin/wrapper"), "#!/bin/sh\nexec \"$@\"\n", executable);
        QProcessEnvironment session;
        session.insert(QStringLiteral("PATH"), root.path() + QStringLiteral("/bin:/usr/bin"));
        LaunchSettings settings;
        settings.commandPrefix = QStringLiteral("wrapper -f --");
        settings.gameArguments = {QStringLiteral("-logFile"), root.path() + QStringLiteral("/p.log")};
        auto spec = buildLaunchSpec(profileFor(gameDir, root.path() + QStringLiteral("/home")), session, settings);
        QVERIFY(spec.ok());
        QCOMPARE(spec->program, root.path() + QStringLiteral("/bin/wrapper"));
        QCOMPARE(spec->arguments, (QStringList{"-f", "--", gameDir + "/Bin/Hearthstone.x86_64", "-logFile", root.path() + "/p.log"}));
        QCOMPARE(spec->playerLog, root.path() + QStringLiteral("/p.log"));

        settings.commandPrefix = QStringLiteral("no-such-program-tavern --");
        auto missing = buildLaunchSpec(profileFor(gameDir, root.path() + QStringLiteral("/home")), session, settings);
        QVERIFY(!missing.ok());
        QCOMPARE(missing.failure().kind, LaunchError::PrefixNotFound);
    }

    void prepareAppliesTheDefaultLowRule()
    {
        QTemporaryDir root;
        const QString gameDir = makeFakeGame(root.path(), "exit 0\n");
        LaunchSettings settings;
        auto spec = buildLaunchSpec(profileFor(gameDir, root.path() + QStringLiteral("/home")), QProcessEnvironment(), settings);
        QVERIFY(spec.ok());
        auto prepared = prepareLaunch(*spec);
        QVERIFY(prepared.ok());
        QVERIFY(*prepared);
        const QString options = root.path() + QStringLiteral("/home/Library/Preferences/Blizzard/Hearthstone/options.txt");
        QCOMPARE(readAll(options), QByteArray("graphicsquality=0\n"));
        // A second start keeps it; a user's choice is never overridden.
        writeFile(options, "graphicsquality=2\n");
        auto again = prepareLaunch(*spec);
        QVERIFY(again.ok());
        QVERIFY(!*again);
        QCOMPARE(readAll(options), QByteArray("graphicsquality=2\n"));

        QTemporaryDir other;
        const QString otherGame = makeFakeGame(other.path(), "exit 0\n");
        settings.defaultLowGraphics = false;
        auto keep = buildLaunchSpec(profileFor(otherGame, other.path() + QStringLiteral("/home")), QProcessEnvironment(), settings);
        QVERIFY(keep.ok());
        auto kept = prepareLaunch(*keep);
        QVERIFY(kept.ok());
        QVERIFY(!*kept);
        QVERIFY(!QFile::exists(other.path() + QStringLiteral("/home/Library/Preferences/Blizzard/Hearthstone/options.txt")));
    }

    // --- the process handle -----------------------------------------------
    void startDoesNotBlockAndPassesEnvironmentAndDirectory()
    {
        QTemporaryDir root;
        const LaunchSpec spec = fakeSpec(root.path(),
                                         "sleep 1\n"
                                         "pwd > \"$HOME/cwd.txt\"\n"
                                         "env | sort > \"$HOME/env.txt\"\n"
                                         "printf '%s\\n' \"$@\" > \"$HOME/args.txt\"\n"
                                         "echo to-stdout; echo to-stderr >&2\n"
                                         "cut -d' ' -f6 /proc/$$/stat > \"$HOME/sid.txt\"\n"
                                         "echo $$ > \"$HOME/pid.txt\"\n"
                                         "read line || echo stdin-empty > \"$HOME/stdin.txt\"\n"
                                         "sleep 16\n",
                                         {QStringLiteral("one"), QStringLiteral("two words")});
        const Run run = runProcess(spec, 3000);
        QVERIFY(run.exit);
        QVERIFY2(run.startReturnedMs < 500, qPrintable(QString::number(run.startReturnedMs)));
        const QString home = spec.homeRoot;
        QCOMPARE(readAll(home + "/cwd.txt").trimmed(), spec.workingDirectory.toUtf8());
        const QByteArray env = readAll(home + "/env.txt");
        QVERIFY(env.contains("HOME=" + home.toUtf8() + "\n"));
        QVERIFY(env.contains("USER=test-user\n"));
        QVERIFY(env.contains("XDG_STATE_HOME=" + home.toUtf8() + "/.local/state\n"));
        QCOMPARE(readAll(home + "/args.txt"), QByteArray("one\ntwo words\n"));
        // stdout and stderr both in the output log; stdin is /dev/null.
        const QByteArray output = readAll(spec.outputLog);
        QVERIFY(output.contains("to-stdout") && output.contains("to-stderr"));
        QCOMPARE(readAll(home + "/stdin.txt").trimmed(), QByteArray("stdin-empty"));
        // Its own session: the session id is its pid.
        QCOMPARE(readAll(home + "/sid.txt").trimmed(), readAll(home + "/pid.txt").trimmed());
        QCOMPARE(run.exit->outcome, ExitReport::Outcome::Stopped);
        QCOMPARE(run.exit->signal, SIGTERM);
        QVERIFY(!run.exit->killed);
    }

    void earlyExitIsAFailedStartWithTheLogTail()
    {
        QTemporaryDir root;
        const QString playerLog = root.path() + QStringLiteral("/Player.log");
        const LaunchSpec spec = fakeSpec(root.path(),
                                         "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45; do\n"
                                         "  echo \"player line $i\" >> \"$2\"\n"
                                         "done\n"
                                         "echo 'DllNotFoundException: OSXWindowManagement' >> \"$2\"\n"
                                         "echo 'output before dying'\n"
                                         "exit 3\n",
                                         {QStringLiteral("-logFile"), playerLog});
        const Run run = runProcess(spec);
        QVERIFY(run.exit);
        QCOMPARE(run.exit->outcome, ExitReport::Outcome::FailedStart);
        QCOMPARE(run.exit->exitCode, 3);
        QCOMPARE(run.exit->signal, 0);
        const QStringList tail = run.exit->playerLogTail.split(QLatin1Char('\n'));
        QCOMPARE(tail.size(), logTailLines);
        QCOMPARE(tail.last(), QStringLiteral("DllNotFoundException: OSXWindowManagement"));
        QCOMPARE(tail.first(), QStringLiteral("player line 7"));  // 46 lines, the last 40
        QVERIFY(run.exit->outputTail.contains(QStringLiteral("output before dying")));
    }

    // After the game (gameend.h): the run's login log says the saved login
    // was refused, which is recorded; its Player.log is kept beside the
    // game's output under the same time stamp. The "game" writes both as
    // the real one does: Logs/Hearthstone_<local time>/Login.log in its
    // working directory, Player.log where -logFile says.
    void afterTheGameTheLoginIsReadAndItsLogKept()
    {
        QTemporaryDir root;
        const QString playerLog = root.path() + QStringLiteral("/home/.config/unity3d/Blizzard Entertainment/Hearthstone/Player.log");
        QDir().mkpath(QFileInfo(playerLog).absolutePath());
        const LaunchSpec spec = fakeSpec(root.path(),
                                         "d=\"Logs/Hearthstone_$(date +%Y_%m_%d_%H_%M_%S)\"\n"
                                         "mkdir -p \"$d\"\n"
                                         "printf 'I 17:51:21.6 Beginning processing login challenges\\n"
                                         "I 17:51:22.6 Processing challenge, previous login challenge attempts 0\\n"
                                         "I 17:51:22.6 LoginService LoginService.UpdateStatus:Success\\n"
                                         "I 17:51:22.8 Multiple attempts likely failed with same auth token, clearing authentication data\\n"
                                         "E 17:51:22.9 Failed to get token to respond to login challenge\\n' > \"$d/Login.log\"\n"
                                         "echo 'the player log of this run' >> \"$2\"\n",
                                         {QStringLiteral("-logFile"), playerLog});
        // A made-up saved login beside the game directory (only its time
        // and size are looked at).
        writeFile(tavern::game::tokenStorePath(spec.workingDirectory), QByteArray(48, 'x'));
        const Run run = runProcess(spec, -1, std::chrono::milliseconds(2000), 0);
        QVERIFY(run.exit);
        QVERIFY(run.exit->startedAtMs > 0);
        const QString record = root.path() + QStringLiteral("/state/tavern/game-login.json");
        const AfterGame after = afterGame(spec, *run.exit, record);
        QVERIFY2(after.problems.isEmpty(), qPrintable(after.problems.join(u'\n')));
        QCOMPARE(tavern::game::nameOf(after.login), QStringLiteral("refused"));
        QVERIFY(after.loginRecorded);
        QVERIFY(after.loginRefused);
        QVERIFY(tavern::game::savedLoginRefused(record, spec.workingDirectory));
        // The copy shares the output log's time stamp.
        const QString stamp = QFileInfo(spec.outputLog).fileName().mid(5).chopped(4);
        QCOMPARE(after.playerLog.copy, spec.homeRoot + QStringLiteral("/.local/state/tavern/player-") + stamp + QStringLiteral(".log"));
        QCOMPARE(readAll(after.playerLog.copy), QByteArray("the player log of this run\n"));
        // The record holds nothing of the log.
        QVERIFY(!readAll(record).contains("challenge"));

        // Without a record path the login is read, nothing is recorded.
        QTemporaryDir other;
        const AfterGame unrecorded = afterGame(spec, *run.exit, {});
        QCOMPARE(tavern::game::nameOf(unrecorded.login), QStringLiteral("refused"));
        QVERIFY(!unrecorded.loginRecorded && !unrecorded.loginRefused);
    }

    void anOldPlayerLogIsNotPassedOffAsThisRun()
    {
        QTemporaryDir root;
        const QString playerLog = root.path() + QStringLiteral("/Player.log");
        writeFile(playerLog, "an earlier run's line\n");
        QFile old(playerLog);
        QVERIFY(old.open(QIODevice::ReadWrite));
        QVERIFY(old.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        old.close();
        const LaunchSpec spec = fakeSpec(root.path(), "exit 1\n", {QStringLiteral("-logFile"), playerLog});
        const Run run = runProcess(spec);
        QVERIFY(run.exit);
        QCOMPARE(run.exit->outcome, ExitReport::Outcome::FailedStart);
        QVERIFY(run.exit->playerLogTail.isEmpty());
    }

    void aCrashReportsTheSignal()
    {
        QTemporaryDir root;
        const Run run = runProcess(fakeSpec(root.path(), "kill -SEGV $$\nsleep 5\n"));
        QVERIFY(run.exit);
        QCOMPARE(run.exit->outcome, ExitReport::Outcome::FailedStart);
        QCOMPARE(run.exit->signal, SIGSEGV);
    }

    // The self-test's log move across file systems copies the
    // whole tree (a subdirectory the game made too) and checks it before
    // the source goes; with a part it cannot copy it removes nothing.
    void aLogTreeMovesWholeOrNotAtAll()
    {
        const auto tree = [](const QString &root) {
            QDir().mkpath(root + QStringLiteral("/diagnostics/deeper"));
            writeFile(root + QStringLiteral("/Hearthstone.log"), QByteArray(70000, 'h'));
            writeFile(root + QStringLiteral("/.hidden"), "dot\n");
            writeFile(root + QStringLiteral("/diagnostics/crash.txt"), "crash\n");
            writeFile(root + QStringLiteral("/diagnostics/deeper/trace.bin"), QByteArray(5000, '\x01'));
        };
        const auto listing = [](const QString &root) {
            QStringList all;
            QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString path = it.next();
                struct stat info {};
                const bool plain = ::lstat(QFile::encodeName(path).constData(), &info) == 0 && S_ISREG(info.st_mode);
                all.append(path.mid(root.size()) + QStringLiteral(" ") + QString::number(plain ? info.st_size : -1)
                           + QStringLiteral(" ") + QString::fromLatin1(plain ? QCryptographicHash::hash(readAll(path), QCryptographicHash::Md5).toHex() : QByteArray()));
            }
            all.sort();
            return all;
        };
        QTemporaryDir from;
        QTemporaryDir to;
        tree(from.path() + QStringLiteral("/Logs-1"));
        const QStringList before = listing(from.path() + QStringLiteral("/Logs-1"));
        QCOMPARE(before.size(), 6);
        // The copy path, as across file systems.
        QString why;
        QVERIFY2(moveDirectoryTree(from.path() + QStringLiteral("/Logs-1"), to.path() + QStringLiteral("/Logs-1"), &why, false),
                 qPrintable(why));
        QCOMPARE(listing(to.path() + QStringLiteral("/Logs-1")), before);
        QVERIFY(!QFileInfo::exists(from.path() + QStringLiteral("/Logs-1")));

        // A real second file system where there is one (/dev/shm next to
        // the temporary directory): rename fails with EXDEV there.
        struct stat tmp {}, shm {};
        if (::stat(QFile::encodeName(QDir::tempPath()).constData(), &tmp) == 0 && ::stat("/dev/shm", &shm) == 0
            && tmp.st_dev != shm.st_dev && QFileInfo(QStringLiteral("/dev/shm")).isWritable()) {
            QTemporaryDir other(QStringLiteral("/dev/shm/tavern-logs-XXXXXX"));
            QVERIFY(other.isValid());
            tree(from.path() + QStringLiteral("/Logs-2"));
            QVERIFY2(moveDirectoryTree(from.path() + QStringLiteral("/Logs-2"), other.path() + QStringLiteral("/Logs-2"), &why),
                     qPrintable(why));
            QCOMPARE(listing(other.path() + QStringLiteral("/Logs-2")), before);
            QVERIFY(!QFileInfo::exists(from.path() + QStringLiteral("/Logs-2")));
        } else {
            qInfo("no second file system next to the temporary directory; the copy path was tested alone");
        }

        // A part that is not a plain file: nothing removed, nothing left.
        tree(from.path() + QStringLiteral("/Logs-3"));
        QCOMPARE(::mkfifo(QFile::encodeName(from.path() + QStringLiteral("/Logs-3/diagnostics/pipe")).constData(), 0600), 0);
        QVERIFY(!moveDirectoryTree(from.path() + QStringLiteral("/Logs-3"), to.path() + QStringLiteral("/Logs-3"), &why, false));
        QVERIFY2(why.contains(QStringLiteral("not a plain file")), qPrintable(why));
        QVERIFY(QFileInfo::exists(from.path() + QStringLiteral("/Logs-3/diagnostics/pipe")));
        QCOMPARE(listing(from.path() + QStringLiteral("/Logs-3")).size(), 7);
        QVERIFY(!QFileInfo::exists(to.path() + QStringLiteral("/Logs-3")));
        // A target that is there already is not merged into.
        QVERIFY(QDir().mkpath(to.path() + QStringLiteral("/Logs-4")));
        tree(from.path() + QStringLiteral("/Logs-4"));
        QVERIFY(!moveDirectoryTree(from.path() + QStringLiteral("/Logs-4"), to.path() + QStringLiteral("/Logs-4"), &why, false));
        QCOMPARE(listing(from.path() + QStringLiteral("/Logs-4")), before);
    }

    void aLogMoveRemovesOnlyWhatItCopied()
    {
        // The game (or a leftover process) still writes
        // its logs while the self-test moves them. A file added after the
        // tree was listed, and bytes added to a file already copied, must
        // stay in the source and be reported, never removed uncopied; and a
        // copy is compared in pieces, so a difference past the first piece
        // of a large file is found too.
        QTemporaryDir from;
        QTemporaryDir to;
        const QString source = from.path() + QStringLiteral("/Logs-1");
        writeFile(source + QStringLiteral("/Hearthstone.log"), QByteArray(3 << 20, 'h'));
        writeFile(source + QStringLiteral("/diagnostics/crash.txt"), "crash\n");
        writeFile(source + QStringLiteral("/still-written.log"), "first line\n");
        QString why;
        tavern::launch::testing::moveCheckpoint = [&](QStringView point, const QString &) {
            if (point != u"verified")
                return;
            writeFile(source + QStringLiteral("/diagnostics/late.txt"), "written after the listing\n");
            QFile grow(source + QStringLiteral("/still-written.log"));
            QVERIFY(grow.open(QIODevice::Append));
            grow.write("a line after the copy\n");
        };
        const bool moved = moveDirectoryTree(source, to.path() + QStringLiteral("/Logs-1"), &why, false);
        tavern::launch::testing::moveCheckpoint = nullptr;
        QVERIFY2(moved, qPrintable(why));
        QCOMPARE(readAll(source + QStringLiteral("/diagnostics/late.txt")), QByteArray("written after the listing\n"));
        QCOMPARE(readAll(source + QStringLiteral("/still-written.log")), QByteArray("first line\na line after the copy\n"));
        QVERIFY2(why.contains(QStringLiteral("left")), qPrintable(why));
        // What was copied and did not change is gone from the source.
        QVERIFY(!QFileInfo::exists(source + QStringLiteral("/Hearthstone.log")));
        QVERIFY(!QFileInfo::exists(source + QStringLiteral("/diagnostics/crash.txt")));
        QCOMPARE(readAll(to.path() + QStringLiteral("/Logs-1/Hearthstone.log")).size(), 3 << 20);

        // One byte of a copy changed past its first megabyte: no move.
        const QString second = from.path() + QStringLiteral("/Logs-2");
        writeFile(second + QStringLiteral("/Hearthstone.log"), QByteArray(3 << 20, 'h'));
        tavern::launch::testing::moveCheckpoint = [&](QStringView point, const QString &copy) {
            if (point != u"written" || !copy.endsWith(QStringLiteral("Hearthstone.log")))
                return;
            QFile file(copy);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.seek((5 << 20) / 2));
            file.write("x");
        };
        const bool damaged = moveDirectoryTree(second, to.path() + QStringLiteral("/Logs-2"), &why, false);
        tavern::launch::testing::moveCheckpoint = nullptr;
        QVERIFY(!damaged);
        QCOMPARE(readAll(second + QStringLiteral("/Hearthstone.log")), QByteArray(3 << 20, 'h'));
        QVERIFY(!QFileInfo::exists(to.path() + QStringLiteral("/Logs-2")));
    }

    // A reference names one process (number and start time) and
    // signals its group only while that number is still the game's.
    void aProcessReferenceIsBoundToOneProcess()
    {
        QProcess child;
        child.setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession);
        child.start(QStringLiteral("sleep"), {QStringLiteral("30")});
        QVERIFY(child.waitForStarted());
        const qint64 pid = child.processId();
        const QString start = processStartTime(pid);
        QVERIFY(!start.isEmpty());
        // Another start time is another process: no reference.
        QVERIFY(!ProcessRef::open(pid, start + QStringLiteral("1")));
        QVERIFY(!ProcessRef::open(0));
        auto ref = ProcessRef::open(pid, start);
        QVERIFY(ref);
        QVERIFY(ref->alive());
        QCOMPARE(ref->pid(), pid);
        QCOMPARE(ref->startTime(), start);
        qInfo() << "held by a pidfd:" << ref->pinned();
        QVERIFY(ref->signalGroup(SIGTERM));
        QVERIFY(child.waitForFinished(5000));
        QCOMPARE(child.exitStatus(), QProcess::CrashExit);
        // Collected: the reference knows it is gone and sends nothing.
        QVERIFY(!ref->alive());
        QVERIFY(!ref->signalGroup(SIGKILL));
        // A moved reference is the same process.
        ProcessRef moved = std::move(*ref);
        QVERIFY(!moved.alive());
    }

    void aGroupSignalNeverReachesAReusedNumber()
    {
        // The game's group ends and its number is given
        // to a new group leader between the reference's check and the
        // signal. The signal must not reach the new group. A process
        // number is made to change hands on purpose in a PID namespace of
        // this test's own (unprivileged: a user namespace owns it, and
        // ns_last_pid there picks the next number).
        const uid_t uid = ::getuid();
        const gid_t gid = ::getgid();
        const pid_t outer = ::fork();
        QVERIFY(outer >= 0);
        if (outer == 0) {
            auto put = [](const char *path, const QByteArray &text) {
                const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
                const bool done = fd >= 0 && ::write(fd, text.constData(), std::size_t(text.size())) == text.size();
                if (fd >= 0)
                    ::close(fd);
                return done;
            };
            if (::unshare(CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNS) != 0 || !put("/proc/self/setgroups", "deny")
                || !put("/proc/self/uid_map", QByteArray::number(uid) + ' ' + QByteArray::number(uid) + " 1")
                || !put("/proc/self/gid_map", QByteArray::number(gid) + ' ' + QByteArray::number(gid) + " 1"))
                ::_exit(77);
            const pid_t init = ::fork();
            if (init < 0)
                ::_exit(77);
            if (init == 0) {
                // PID 1 of the new namespace, with its own /proc.
                if (::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0
                    || ::mount("proc", "/proc", "proc", 0, nullptr) != 0)
                    ::_exit(77);
                auto leader = [] {
                    const pid_t pid = ::fork();
                    if (pid == 0) {
                        ::signal(SIGTERM, SIG_DFL);
                        ::setsid();
                        for (;;)
                            ::pause();
                    }
                    return pid;
                };
                const pid_t game = leader();
                ::usleep(50000);
                auto ref = ProcessRef::open(game);
                if (!ref)
                    ::_exit(20);
                if (!ref->pinned())
                    ::_exit(77);
                pid_t newcomer = -1;
                tavern::launch::testing::beforeGroupSignal = [&] {
                    // The game ends and is collected; the next process gets
                    // its number and leads a group of that number.
                    ::kill(game, SIGKILL);
                    ::waitpid(game, nullptr, 0);
                    put("/proc/sys/kernel/ns_last_pid", QByteArray::number(game - 1));
                    newcomer = leader();
                    ::usleep(50000);
                };
                static_cast<void>(ref->signalGroup(SIGTERM));
                tavern::launch::testing::beforeGroupSignal = nullptr;
                if (newcomer != game)
                    ::_exit(77);
                // Time for a signal to take effect (the default action of
                // SIGTERM ends it; the test's own handlers are reset).
                ::usleep(200000);
                int status = 0;
                const bool untouched = ::waitpid(newcomer, &status, WNOHANG) == 0;
                ::kill(newcomer, SIGKILL);
                ::waitpid(newcomer, nullptr, 0);
                ::_exit(untouched ? 0 : 21);
            }
            int status = 0;
            ::waitpid(init, &status, 0);
            ::_exit(WIFEXITED(status) ? WEXITSTATUS(status) : 22);
        }
        int status = 0;
        QCOMPARE(::waitpid(outer, &status, 0), outer);
        QVERIFY(WIFEXITED(status));
        if (WEXITSTATUS(status) == 77)
            QSKIP("this system does not let a user make a PID namespace with a pidfd");
        QVERIFY2(WEXITSTATUS(status) != 21, "the group signal reached the new group that got the game's number");
        QCOMPARE(WEXITSTATUS(status), 0);
    }

    void stopEscalatesToKillAndTakesTheWholeGroup()
    {
        QTemporaryDir root;
        // Ignores SIGTERM and leaves a grandchild, like a prefix would.
        const LaunchSpec spec = fakeSpec(root.path(),
                                         "trap '' TERM\n"
                                         "sh -c 'trap \"\" TERM; echo $$ > \"$HOME/grandchild.tmp\"; mv \"$HOME/grandchild.tmp\" \"$HOME/grandchild.txt\"; while :; do sleep 1; done' &\n"
                                         "while :; do sleep 1; done\n");
        const Run run = runProcess(spec, 1500, std::chrono::milliseconds(700));
        QVERIFY(run.exit);
        QCOMPARE(run.exit->outcome, ExitReport::Outcome::Stopped);
        QVERIFY(run.exit->killed);
        QCOMPARE(run.exit->signal, SIGKILL);
        const qint64 grandchild = readAll(spec.homeRoot + QStringLiteral("/grandchild.txt")).trimmed().toLongLong();
        QVERIFY(grandchild > 0);
        QTRY_VERIFY_WITH_TIMEOUT(!processExists(grandchild), 3000);
    }

    void aLongRunThatEndsByItselfIsAnExit()
    {
        QTemporaryDir root;
        // Under the failed-start limit would be a failed start, so this one
        // takes longer. The limit is set to 1.5 s here (the real 15 s would
        // cost the gate 15 s); the rule is the same.
        constexpr qint64 limit = 1500;
        const Run run = runProcess(fakeSpec(root.path(), "sleep 1.7\nexit 0\n"), -1, std::chrono::milliseconds(2000), limit);
        QVERIFY(run.exit);
        QCOMPARE(run.exit->outcome, ExitReport::Outcome::Exited);
        QCOMPARE(run.exit->exitCode, 0);
        QVERIFY(run.exit->runtimeMs >= limit);
        // Well inside the real limit: only the setting made it an exit.
        QVERIFY(run.exit->runtimeMs < earlyExitMs);
    }

    // A program that is not there never runs. Qt says so in one of two
    // ways: a failure to start (measured with Qt 6.12), or a child that ends
    // at once with status 255 (measured with Qt 6.8.2 on Debian 13). The
    // window turns both into the same Launch error ("Hearthstone did not start.";
    // src/app/realbackend.cpp, failedToStart and gameEnded), so either is
    // right; a run of the game is not.
    void aMissingProgramFailsToStart()
    {
        QTemporaryDir root;
        LaunchSpec spec = fakeSpec(root.path(), "exit 0\n");
        QFile::remove(spec.program);
        const Run run = runProcess(spec);
        QVERIFY(run.exit || run.startFailure);
        if (run.startFailure) {
            qInfo("Qt reported a failure to start: %s", qPrintable(run.startFailure->message));
            QVERIFY(!run.exit);
            QCOMPARE(run.startFailure->kind, LaunchError::StartFailed);
        } else {
            qInfo("Qt reported an exit after %lld ms with status %d", run.exit->runtimeMs, run.exit->exitCode);
            QCOMPARE(run.exit->outcome, ExitReport::Outcome::FailedStart);
            QVERIFY2(run.exit->exitCode != 0 || run.exit->signal != 0, qPrintable(QString::number(run.exit->exitCode)));
        }
    }

    // --- the dllmap block -------------------------------------------------
    void dllmapBlockRoundTripsByteForByte()
    {
        QByteArray config = readAll(sourceRoot + QStringLiteral("/reference/unity-player/6000.3.11f1/Data/MonoBleedingEdge/etc/mono/config"));
        if (config.isEmpty())
            config = "<?xml version=\"1.0\"?>\n<configuration>\n\t<dllmap dll=\"libc\" target=\"libc.so.6\" os=\"!windows\"/>\n</configuration>\n";
        const QStringList lines{QStringLiteral("<dllmap dll=\"/a\" target=\"A\" os=\"!windows\"/>"),
                                QStringLiteral("<dllmap dll=\"/b\" target=\"B\" os=\"!windows\"/>")};
        const auto with = unity::withDllmapBlock(config, lines);
        QVERIFY(with);
        QVERIFY(*with != config);
        QCOMPARE(unity::withoutDllmapBlock(*with).value(), config);
        QCOMPARE(unity::dllmapBlockLines(*with).value(), lines);
        // Installing again replaces the block instead of adding a second one.
        const auto twice = unity::withDllmapBlock(*with, lines);
        QCOMPARE(twice.value(), *with);
        QCOMPARE(with->count(unity::dllmapBegin), 1);
        QVERIFY(!unity::dllmapBlockLines(config));
        // A begin without an end is not silently "no block".
        QVERIFY(!unity::withoutDllmapBlock(QByteArray(unity::dllmapBegin) + "\n<dllmap/>"));
        // <configurationX> is not the configuration element.
        QVERIFY(!unity::withDllmapBlock("<configurationX>\n</configurationX>\n", lines));
    }

    // --- coverage -----------------------------------------------------------
    void coverageNamesWhatIsMissing()
    {
        StandInSet set;
        set.libraries.push_back(StandInLibrary{QStringLiteral("CoreFoundation"), QStringLiteral("libCoreFoundation.so"), 1, {},
                                               {QStringLiteral("/System/CF")}});
        set.notStubbed.insert(QStringLiteral("libc"));
        std::vector<QSet<QString>> exports{{QStringLiteral("CFRelease")}};
        std::vector<AssemblyImports> imports{
            {QStringLiteral("a.dll"),
             {{QStringLiteral("/System/CF"), QStringLiteral("CFRelease"), QStringLiteral("m")},
              {QStringLiteral("libc"), QStringLiteral("open"), QStringLiteral("m")}}}};
        QVERIFY(coverageOf(imports, set, exports).complete());
        imports[0].imports.push_back({QStringLiteral("/System/CF"), QStringLiteral("CFRetain"), QStringLiteral("m")});
        imports[0].imports.push_back({QStringLiteral("NewPlugin"), QStringLiteral("Init"), QStringLiteral("m")});
        const Coverage coverage = coverageOf(imports, set, exports);
        QCOMPARE(coverage.missingFunctions, QStringList{QStringLiteral("/System/CF: CFRetain")});
        QCOMPARE(coverage.unknownModules, QStringList{QStringLiteral("NewPlugin")});
        QVERIFY(coverage.describe().contains(QStringLiteral("CFRetain")));
    }

    // --- default answers ---------------------------------------------------
    // A set as stubs/build makes it: a stand-in with a library line, one
    // answered by name (no line), and the defaults library.
    static StandInSet defaultsSet(bool withDefaults = true)
    {
        StandInSet set;
        set.libraries.push_back(StandInLibrary{QStringLiteral("CoreFoundation"), QStringLiteral("libCoreFoundation.so"), 1, {},
                                               {QStringLiteral("/System/CF")}});
        set.libraries.push_back(StandInLibrary{QStringLiteral("NativeApiMac"), QStringLiteral("libNativeApiMac.so"), 1, {},
                                               {QStringLiteral("NativeApiMac")}});
        if (withDefaults)
            set.libraries.push_back(StandInLibrary{QStringLiteral("tavern-defaults"), QStringLiteral("libtavern-defaults.so"), 1, {}, {}});
        set.notStubbed.insert(QStringLiteral("libc"));
        set.dllmapLines = {QStringLiteral("<dllmap dll=\"/System/CF\" target=\"CoreFoundation\" os=\"!windows\"/>")};
        return set;
    }
    static std::vector<QSet<QString>> defaultsExports()
    {
        QSet<QString> answers;
        for (int i = 0; i < defaultSlots; ++i)
            answers.insert(QLatin1String(defaultsSymbol) + QString::number(i));
        return {{QStringLiteral("CFRelease")}, {QStringLiteral("T5_Initialize")}, answers};
    }
    static NativeImport imported(const char *module, const char *function, ReturnShape shape)
    {
        return NativeImport{QString::fromLatin1(module), QString::fromLatin1(function), QStringLiteral("m"), shape};
    }

    void anAddedImportGetsTheDefaultAnswerForItsReturn()
    {
        const StandInSet set = defaultsSet();
        std::vector<AssemblyImports> imports{{QStringLiteral("a.dll"),
                                              {imported("/System/CF", "CFRelease", ReturnShape::Void),
                                               imported("NativeApiMac", "T5_Initialize", ReturnShape::Void),
                                               imported("libc", "open", ReturnShape::Integer)}}};
        // Nothing added: nothing answered, no entry.
        DefaultPlan plan = planDefaults(imports, set, defaultsExports(), {});
        QVERIFY(plan.answered.empty() && plan.unanswered.empty() && plan.entryLines.isEmpty() && plan.selfLines.isEmpty() && plan.refused.isEmpty());

        // One added import of each return the answer serves.
        imports[0].imports.push_back(imported("/System/CF", "CFNewInteger", ReturnShape::Integer));
        imports[0].imports.push_back(imported("/System/CF", "CFNewFloat", ReturnShape::Float));
        imports[0].imports.push_back(imported("NativeApiMac", "T5_NewPointer", ReturnShape::Pointer));
        imports[0].imports.push_back(imported("NativeApiMac", "T5_NewVoid", ReturnShape::Void));
        plan = planDefaults(imports, set, defaultsExports(), {});
        QVERIFY(plan.refused.isEmpty());
        const std::vector<DefaultAnswer> expected{
            {QStringLiteral("/System/CF"), QStringLiteral("CFNewFloat"), QStringLiteral("float"), QStringLiteral("tavern_default_0")},
            {QStringLiteral("/System/CF"), QStringLiteral("CFNewInteger"), QStringLiteral("integer"), QStringLiteral("tavern_default_1")},
            {QStringLiteral("NativeApiMac"), QStringLiteral("T5_NewPointer"), QStringLiteral("pointer"), QStringLiteral("tavern_default_2")},
            {QStringLiteral("NativeApiMac"), QStringLiteral("T5_NewVoid"), QStringLiteral("void"), QStringLiteral("tavern_default_3")}};
        QCOMPARE(plan.answered, expected);
        QCOMPARE(plan.entryLines.first(),
                 QStringLiteral("<dllmap dll=\"/System/CF\" os=\"!windows\"><dllentry dll=\"tavern-defaults\" name=\"CFNewFloat\" "
                                "target=\"tavern_default_0\"/></dllmap>"));
        QCOMPARE(plan.entryLines.size(), 4);
        // NativeApiMac had no line (Mono found it by name): after its
        // entries it needs one to its own stand-in, or its other functions
        // would go to the defaults library; CoreFoundation has its line.
        QCOMPARE(plan.selfLines, QStringList{QStringLiteral("<dllmap dll=\"NativeApiMac\" target=\"NativeApiMac\" os=\"!windows\"/>")});
        // The same input gives the same plan.
        const DefaultPlan again = planDefaults(imports, set, defaultsExports(), {});
        QCOMPARE(again.answered, plan.answered);
        QCOMPARE(again.entryLines, plan.entryLines);
        // A removed import: its entry goes, and the rest are numbered anew.
        imports[0].imports.erase(imports[0].imports.begin() + 3);  // CFNewInteger
        plan = planDefaults(imports, set, defaultsExports(), {});
        QCOMPARE(int(plan.answered.size()), 3);
        QCOMPARE(plan.answered[1].function, QStringLiteral("T5_NewPointer"));
        QCOMPARE(plan.answered[1].answer, QStringLiteral("tavern_default_1"));
    }

    void whatTheAnswerCannotServeIsNamedAndLeft()
    {
        const StandInSet set = defaultsSet();
        std::vector<AssemblyImports> imports{{QStringLiteral("a.dll"),
                                              {imported("/System/CF", "CFRangeMake", ReturnShape::Struct),
                                               imported("NativeApiMac", "T5_Generic", ReturnShape::Unknown),
                                               // A module without a stand-in: a macOS framework and a plug-in name get
                                               // defaults; Linux and Windows names and what Mono's config maps do not.
                                               imported("/System/Library/Frameworks/New.framework/New", "NewCall", ReturnShape::Integer),
                                               imported("NewPlugin", "NewPluginInit", ReturnShape::Void),
                                               imported("libdl.so.2", "dlinfo", ReturnShape::Integer),
                                               imported("user32.DLL", "MessageBoxW", ReturnShape::Integer),
                                               imported("libgtk-x11-2.0", "gtk_init", ReturnShape::Void),
                                               imported("SomeMappedName", "f", ReturnShape::Void),
                                               // One function imported twice, once returning a struct: no answer.
                                               imported("NativeApiMac", "T5_Twice", ReturnShape::Integer),
                                               imported("NativeApiMac", "T5_Twice", ReturnShape::Struct)}}};
        const DefaultPlan plan = planDefaults(imports, set, defaultsExports(), {QStringLiteral("i:somemappedname")});
        QVERIFY(plan.refused.isEmpty());
        QCOMPARE(int(plan.answered.size()), 2);
        QCOMPARE(plan.answered[0].module, QStringLiteral("/System/Library/Frameworks/New.framework/New"));
        QCOMPARE(plan.answered[1].module, QStringLiteral("NewPlugin"));
        // A module without a stand-in needs no library line.
        QVERIFY(plan.selfLines.isEmpty());
        QStringList reasons;
        for (const Unanswered &left : plan.unanswered)
            reasons.append(left.module + u':' + left.function + u':' + left.reason);
        QCOMPARE(reasons, (QStringList{QStringLiteral("/System/CF:CFRangeMake:returns a struct by value"),
                                       QStringLiteral("NativeApiMac:T5_Generic:its return type cannot be read"),
                                       QStringLiteral("NativeApiMac:T5_Twice:returns a struct by value"),
                                       QStringLiteral("SomeMappedName:f:left to Mono: it names a library Mono looks for itself"),
                                       QStringLiteral("libdl.so.2:dlinfo:left to Mono: it names a library Mono looks for itself"),
                                       QStringLiteral("libgtk-x11-2.0:gtk_init:left to Mono: it names a library Mono looks for itself"),
                                       QStringLiteral("user32.DLL:MessageBoxW:left to Mono: it names a library Mono looks for itself")}));
    }

    void withoutDefaultsOrWithTooManyTheInstallIsRefused()
    {
        std::vector<AssemblyImports> imports{{QStringLiteral("a.dll"), {imported("NativeApiMac", "T5_New", ReturnShape::Integer)}}};
        // A set built before the defaults library existed.
        std::vector<QSet<QString>> exports = defaultsExports();
        exports.pop_back();
        DefaultPlan plan = planDefaults(imports, defaultsSet(false), exports, {});
        QCOMPARE(plan.refused, QStringList{QStringLiteral("NativeApiMac: T5_New")});
        QVERIFY(plan.entryLines.isEmpty());
        // More functions than answers.
        imports[0].imports.clear();
        for (int i = 0; i <= defaultSlots; ++i)
            imports[0].imports.push_back(NativeImport{QStringLiteral("NativeApiMac"), QStringLiteral("T5_New%1").arg(i, 3, 10, QLatin1Char('0')),
                                                      QStringLiteral("m"), ReturnShape::Integer});
        plan = planDefaults(imports, defaultsSet(), defaultsExports(), {});
        QCOMPARE(int(plan.refused.size()), defaultSlots + 1);
        // Exactly as many as there are answers is fine.
        imports[0].imports.pop_back();
        plan = planDefaults(imports, defaultsSet(), defaultsExports(), {});
        QVERIFY(plan.refused.isEmpty());
        QCOMPARE(plan.answered.back().answer, QStringLiteral("tavern_default_255"));
    }

    void monoMappedModulesAreReadOutsideTheBlock()
    {
        const QByteArray config = QByteArray("<configuration>\n\t") + unity::dllmapBegin + "\n\t<dllmap dll=\"/System/CF\" target=\"CoreFoundation\"/>\n\t"
                                  + unity::dllmapEnd + "\n\t<dllmap dll=\"i:cygwin1.dll\" target=\"libc.so.6\" os=\"!windows\" />\n"
                                  "\t<dllmap dll=\"libX11\" target=\"libX11.so.6\" os=\"!windows\" />\n</configuration>\n";
        QCOMPARE(monoMappedModules(config), (QSet<QString>{QStringLiteral("i:cygwin1.dll"), QStringLiteral("libX11")}));
    }

    // --- the readers on real files ----------------------------------------
    void importsMatchThePythonListing()
    {
        const QString listing = qEnvironmentVariable("TAVERN_IMPORTS_JSON");
        const QString managed = qEnvironmentVariable("TAVERN_MANAGED_DIR");
        if (listing.isEmpty() || managed.isEmpty())
            QSKIP("TAVERN_IMPORTS_JSON and TAVERN_MANAGED_DIR not set (tests/launch/run sets them when reference/ exists)");
        const QJsonObject python = QJsonDocument::fromJson(readAll(listing)).object();
        QSet<QString> expected;
        for (const QJsonValue &value : python.value(QStringLiteral("imports")).toArray()) {
            const QJsonObject entry = value.toObject();
            expected.insert(entry.value(QStringLiteral("assembly")).toString() + QLatin1Char('|') + entry.value(QStringLiteral("module")).toString() +
                            QLatin1Char('|') + entry.value(QStringLiteral("entry_point")).toString() + QLatin1Char('|') +
                            entry.value(QStringLiteral("managed")).toObject().value(QStringLiteral("method")).toString());
        }
        auto mine = readManagedDirectory(managed);
        QVERIFY2(mine.ok(), qPrintable(mine.ok() ? QString() : mine.error().message));
        QSet<QString> actual;
        int rows = 0;
        for (const AssemblyImports &assembly : *mine) {
            for (const NativeImport &import : assembly.imports) {
                actual.insert(assembly.assembly + QLatin1Char('|') + import.module + QLatin1Char('|') + import.entryPoint + QLatin1Char('|') + import.method);
                ++rows;
            }
        }
        QCOMPARE(rows, python.value(QStringLiteral("import_count")).toInt());
        QCOMPARE(int(mine->size()), python.value(QStringLiteral("assemblies_read")).toInt());
        const QSet<QString> onlyMine = actual - expected, onlyPython = expected - actual;
        QVERIFY2(onlyMine.isEmpty() && onlyPython.isEmpty(),
                 qPrintable(QStringLiteral("only C++: %1; only Python: %2")
                                .arg(QStringList(onlyMine.begin(), onlyMine.end()).join(", "),
                                     QStringList(onlyPython.begin(), onlyPython.end()).join(", "))));
        qInfo("C++ and Python agree on %d ImplMap rows (%lld distinct) in %d assemblies", rows, qlonglong(actual.size()), int(mine->size()));

        // The return shapes, against the Python tool's signatures: a
        // primitive by its name, a class or pointer as a pointer, a value
        // type by the kind the listing gives it (enum or struct).
        const QJsonObject valueTypes = python.value(QStringLiteral("valuetypes")).toObject();
        const auto shapeOf = [&](const QJsonObject &returned) {
            const QString kind = returned.value(QStringLiteral("kind")).toString(), type = returned.value(QStringLiteral("type")).toString();
            if (kind == QLatin1String("class") || kind == QLatin1String("pointer"))
                return ReturnShape::Pointer;
            if (kind == QLatin1String("valuetype"))
                return valueTypes.value(type).toObject().value(QStringLiteral("kind")).toString() == QLatin1String("enum") ? ReturnShape::Integer
                                                                                                                        : ReturnShape::Struct;
            if (type == QLatin1String("void"))
                return ReturnShape::Void;
            if (type == QLatin1String("string") || type == QLatin1String("object"))
                return ReturnShape::Pointer;
            if (type == QLatin1String("float") || type == QLatin1String("double"))
                return ReturnShape::Float;
            return ReturnShape::Integer;
        };
        // One method name may import one entry point twice (overloads with
        // different managed types), so each key holds a list.
        QHash<QString, QList<ReturnShape>> expectedShapes, actualShapes;
        for (const QJsonValue &value : python.value(QStringLiteral("imports")).toArray()) {
            const QJsonObject entry = value.toObject();
            expectedShapes[entry.value(QStringLiteral("assembly")).toString() + QLatin1Char('|') + entry.value(QStringLiteral("entry_point")).toString()
                           + QLatin1Char('|') + entry.value(QStringLiteral("managed")).toObject().value(QStringLiteral("method")).toString()]
                .append(shapeOf(entry.value(QStringLiteral("signature")).toObject().value(QStringLiteral("return")).toObject()));
        }
        QHash<ReturnShape, int> counts;
        for (const AssemblyImports &assembly : *mine)
            for (const NativeImport &import : assembly.imports) {
                actualShapes[assembly.assembly + QLatin1Char('|') + import.entryPoint + QLatin1Char('|') + import.method].append(import.returns);
                ++counts[import.returns];
            }
        QStringList differ;
        const auto names = [](QList<ReturnShape> shapes) {
            std::sort(shapes.begin(), shapes.end());
            QStringList out;
            for (const ReturnShape shape : shapes)
                out.append(nameOf(shape));
            return out.join(u'/');
        };
        for (auto it = actualShapes.cbegin(); it != actualShapes.cend(); ++it)
            if (names(it.value()) != names(expectedShapes.value(it.key())))
                differ.append(QStringLiteral("%1: C++ %2, Python %3").arg(it.key(), names(it.value()), names(expectedShapes.value(it.key()))));
        QVERIFY2(differ.isEmpty(), qPrintable(differ.mid(0, 10).join(QLatin1String("; "))));
        qInfo("return shapes agree: %d void, %d integer, %d float, %d pointer, %d struct, %d unknown", counts.value(ReturnShape::Void),
              counts.value(ReturnShape::Integer), counts.value(ReturnShape::Float), counts.value(ReturnShape::Pointer),
              counts.value(ReturnShape::Struct), counts.value(ReturnShape::Unknown));
    }

    void importReaderSurvivesDamagedFiles()
    {
        const QString managed = qEnvironmentVariable("TAVERN_MANAGED_DIR");
        if (managed.isEmpty())
            QSKIP("TAVERN_MANAGED_DIR not set");
        const QByteArray original = readAll(managed + QStringLiteral("/blizzard.bgsclient.dll"));
        QVERIFY(!original.isEmpty());
        auto good = readNativeImports(original);
        QVERIFY(good.ok());
        QVERIFY(!good->empty());
        // Every cut in the first 8 KiB and then every 4093rd byte: each is an
        // error (never a crash under the sanitizers), and none is a success.
        int refused = 0;
        for (qsizetype length = 0; length < original.size(); length += length < 8192 ? 1 : 4093) {
            auto cut = readNativeImports(QByteArrayView(original).first(length));
            if (!cut.ok())
                ++refused;
        }
        QVERIFY(refused > 8000);
        // Random byte damage: any answer is fine, but it must be an answer.
        QRandomGenerator random(20261129);
        int failed = 0;
        for (int round = 0; round < 3000; ++round) {
            QByteArray damaged = original;
            for (int i = 0; i < 8; ++i)
                damaged[random.bounded(int(damaged.size() > 65536 ? 65536 : damaged.size()))] = char(random.bounded(256));
            if (!readNativeImports(damaged).ok())
                ++failed;
        }
        qInfo("%d cuts refused; %d of 3000 damaged copies refused, the rest read", refused, failed);
        auto notDotNet = readNativeImports(QByteArray("\x7f" "ELF") + QByteArray(200, '\0'));
        QVERIFY(!notDotNet.ok());
    }

    // Found by fuzz_managedimports: an ImplMap row whose names are empty was
    // read as an import of "" from "", which the stand-in check then looked
    // for. Each name of a real DLL's import is emptied in its #Strings heap
    // (its first byte made a zero) and the file is refused.
    void importWithoutNamesIsMalformed()
    {
        const QString managed = qEnvironmentVariable("TAVERN_MANAGED_DIR");
        if (managed.isEmpty())
            QSKIP("TAVERN_MANAGED_DIR not set");
        const QByteArray original = readAll(managed + QStringLiteral("/Assembly-CSharp-firstpass.dll"));
        auto good = readNativeImports(original);
        QVERIFY(good.ok());
        QCOMPARE(int(good->size()), 1);
        const NativeImport import = good->front();
        // The heap may store a name as the tail of a longer string (ECMA-335
        // II.24.2.3 lets an index point into one), so every "name\0" in the
        // file gets its first byte zeroed.
        const auto emptied = [&original](const QStringList &names) {
            QByteArray damaged = original;
            for (const QString &name : names) {
                const QByteArray wanted = name.toUtf8() + '\0';
                int changed = 0;
                for (qsizetype at = damaged.indexOf(wanted); at >= 0; at = damaged.indexOf(wanted, at + 1), ++changed)
                    damaged[at] = '\0';
                if (changed == 0)
                    return QByteArray();
            }
            return damaged;
        };
        const QByteArray noModule = emptied({import.module});
        QVERIFY(!noModule.isEmpty());
        auto withoutModule = readNativeImports(noModule);
        QVERIFY(!withoutModule.ok());
        QCOMPARE(withoutModule.error().kind, ErrorKind::Malformed);
        QVERIFY2(withoutModule.error().message.contains(QStringLiteral("no module name")), qPrintable(withoutModule.error().message));
        // The entry point falls back to the method's name, so both go.
        QStringList entryNames{import.entryPoint};
        if (import.method != import.entryPoint)
            entryNames.append(import.method);
        const QByteArray noEntry = emptied(entryNames);
        QVERIFY(!noEntry.isEmpty());
        auto withoutEntry = readNativeImports(noEntry);
        QVERIFY(!withoutEntry.ok());
        QCOMPARE(withoutEntry.error().kind, ErrorKind::Malformed);
        QVERIFY2(withoutEntry.error().message.contains(QStringLiteral("no entry point")), qPrintable(withoutEntry.error().message));
    }

    // Found by fuzz_elfexports: a defined global symbol whose name is the
    // empty string, or only a byte order mark, was listed as an export "".
    // Every exported symbol of a built stand-in is pointed at offset 0 of its
    // string table (always the empty string), one at a name of three BOM
    // bytes, and the reader lists none of them.
    void elfSymbolWithoutNameIsNoExport()
    {
        const QString built = qEnvironmentVariable("TAVERN_STUBS_DIR");
        if (built.isEmpty())
            QSKIP("TAVERN_STUBS_DIR not set");
        QByteArray image = readAll(built + QStringLiteral("/lib/libCoreFoundation.so"));
        auto before = readElfExports(image);
        QVERIFY(before.ok());
        QVERIFY(!before->isEmpty());
        const auto u = [&image](qsizetype at, int width) {
            quint64 value = 0;
            for (int i = width - 1; i >= 0; --i)
                value = (value << 8) | quint8(image.at(at + i));
            return value;
        };
        const qsizetype sections = qsizetype(u(0x28, 8));
        const int count = int(u(0x3C, 2));
        int renamed = 0;
        for (int i = 0; i < count; ++i) {
            const qsizetype header = sections + 64 * i;
            if (u(header + 4, 4) != 11)  // SHT_DYNSYM
                continue;
            const qsizetype offset = qsizetype(u(header + 24, 8)), size = qsizetype(u(header + 32, 8));
            for (qsizetype symbol = offset + 24; symbol + 24 <= offset + size; symbol += 24) {
                if (u(symbol + 6, 2) == 0)
                    continue;
                for (int b = 0; b < 4; ++b)
                    image[symbol + b] = '\0';
                // The first one gets a name that is only a byte order mark,
                // which QString::fromUtf8 turns into "" as well.
                if (renamed == 0) {
                    const qsizetype strings = qsizetype(u(sections + 64 * qsizetype(u(header + 40, 4)) + 24, 8));
                    image.replace(strings + 1, 4, QByteArray("\xef\xbb\xbf\0", 4));
                    image[symbol] = '\x01';
                }
                ++renamed;
            }
        }
        QVERIFY(renamed > 0);
        auto after = readElfExports(image);
        QVERIFY(after.ok());
        QVERIFY(!after->contains(QString()));
        QVERIFY(after->isEmpty());
    }

    // Review N3: a table whose offset plus an index would wrap around to
    // the start of the file is refused before it is read, instead of being
    // read from the wrong place.
    void elfTablesOutsideTheFileAreRefused()
    {
        const QString built = qEnvironmentVariable("TAVERN_STUBS_DIR");
        if (built.isEmpty())
            QSKIP("TAVERN_STUBS_DIR not set");
        const QByteArray original = readAll(built + QStringLiteral("/lib/libCoreFoundation.so"));
        QVERIFY(readElfExports(original).ok());
        const auto u = [](const QByteArray &image, qsizetype at, int width) {
            quint64 value = 0;
            for (int i = width - 1; i >= 0; --i)
                value = (value << 8) | quint8(image.at(at + i));
            return value;
        };
        const auto put = [](QByteArray &image, qsizetype at, quint64 value) {
            for (int i = 0; i < 8; ++i)
                image[at + i] = char((value >> (8 * i)) & 0xff);
        };
        const qsizetype sections = qsizetype(u(original, 0x28, 8));
        const int count = int(u(original, 0x3C, 2));
        for (int i = 0; i < count; ++i) {
            const qsizetype header = sections + 64 * i;
            if (u(original, header + 4, 4) != 11)  // SHT_DYNSYM
                continue;
            // .dynsym at 2^64 - 24: its first real entry would be byte 0.
            QByteArray image = original;
            put(image, header + 24, ~quint64(0) - 23);
            const auto wrapped = readElfExports(image);
            QVERIFY(!wrapped.ok());
            QVERIFY2(wrapped.error().message.contains(QStringLiteral("bad .dynsym")), qPrintable(wrapped.error().message));
        }
        // The section header table itself past the end.
        QByteArray image = original;
        put(image, 0x28, ~quint64(0) - 63);
        const auto table = readElfExports(image);
        QVERIFY(!table.ok());
        QVERIFY2(table.error().message.contains(QStringLiteral("outside the file")), qPrintable(table.error().message));
    }

    void elfExportsMatchTheStandInManifest()
    {
        const QString built = qEnvironmentVariable("TAVERN_STUBS_DIR");
        if (built.isEmpty())
            QSKIP("TAVERN_STUBS_DIR not set");
        const QJsonObject manifest = QJsonDocument::fromJson(readAll(built + QStringLiteral("/manifest.json"))).object();
        const QJsonObject libraries = manifest.value(QStringLiteral("libraries")).toObject();
        QVERIFY(!libraries.isEmpty());
        for (auto it = libraries.begin(); it != libraries.end(); ++it) {
            const QJsonObject library = it->toObject();
            auto exports = readElfExportsOfFile(built + QStringLiteral("/lib/") + library.value(QStringLiteral("file")).toString());
            QVERIFY2(exports.ok(), qPrintable(it.key()));
            const QStringList expected = library.value(QStringLiteral("exports")).toObject().keys();
            for (const QString &name : expected)
                QVERIFY2(exports->contains(name), qPrintable(it.key() + QStringLiteral(": ") + name));
        }
        // A system library for contrast; and damage never crashes.
        const QString cLibrary = cLibraryPath();
        QVERIFY2(QFileInfo(cLibrary).isFile(), qPrintable(cLibrary));
        auto libc = readElfExportsOfFile(cLibrary);
        QVERIFY2(libc.ok(), qPrintable(cLibrary));
        QVERIFY(libc->contains(QStringLiteral("malloc")));
        const QByteArray original = readAll(built + QStringLiteral("/lib/libCoreFoundation.so"));
        for (qsizetype length = 0; length < original.size(); length += 7)
            (void)readElfExports(QByteArrayView(original).first(length));
    }

    void selfTestStagesAreTheCardsOrder()
    {
        QStringList names;
        for (const StageTime &stage : selfTestStages())
            names.append(stage.name);
        QCOMPARE(names, (QStringList{"engine", "assemblies", "startup", "battlenet", "login"}));
        QCOMPARE(exitStatusOf(SelfTestResult::Verdict::Passed), 0);
        QCOMPARE(exitStatusOf(SelfTestResult::Verdict::Failed), 1);
        QCOMPARE(exitStatusOf(SelfTestResult::Verdict::Inconclusive), 2);
    }

    // --- the game directory's lock (installlock.h) ---------------------------
    void lockIsExclusiveAndSaysWhoHoldsIt()
    {
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("games/hs"));
        // The lock makes its side directory, not the folder above it.
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("games"))));
        QCOMPARE(lockPathOf(game), root.filePath(QStringLiteral("games/.hs.tavern/lock")));
        QVERIFY(!currentLockHolder(game));
        {
            auto playing = InstallLock::acquire(game, LockPurpose::Play, QStringLiteral("tavern launch"));
            QVERIFY(playing.ok());
            QVERIFY(!playing->tookOver());
            // Everyone else is refused, each with the holder's kind.
            for (const LockPurpose purpose : {LockPurpose::Install, LockPurpose::Repair, LockPurpose::Play, LockPurpose::SelfTest}) {
                auto other = InstallLock::acquire(game, purpose, QStringLiteral("other"));
                QVERIFY(!other.ok());
                QCOMPARE(other.failure().kind, LaunchError::GameRunning);
                QVERIFY2(other.failure().message.contains(QStringLiteral("tavern launch (pid %1").arg(::getpid())),
                         qPrintable(other.failure().message));
            }
            const auto holder = currentLockHolder(game);
            QVERIFY(holder);
            QCOMPARE(holder->purpose, LockPurpose::Play);
            QCOMPARE(holder->pid, qint64(::getpid()));
        }
        // Released: the file and the empty side directory are gone.
        QVERIFY(!QFileInfo::exists(lockPathOf(game)));
        QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("games/.hs.tavern"))));
        QVERIFY(!currentLockHolder(game));
        for (const auto &[purpose, kind] : {std::pair{LockPurpose::Install, LaunchError::InstallRunning},
                                            std::pair{LockPurpose::Repair, LaunchError::InstallRunning},
                                            std::pair{LockPurpose::SelfTest, LaunchError::SelfTestRunning}}) {
            auto held = InstallLock::acquire(game, purpose, QStringLiteral("holder"));
            QVERIFY(held.ok());
            auto other = InstallLock::acquire(game, LockPurpose::Play, QStringLiteral("tavern launch"));
            QVERIFY(!other.ok());
            QCOMPARE(other.failure().kind, kind);
        }
    }

    void theLockStaysExclusiveWhileItsDirectoryComesAndGoes()
    {
        // Every release unlinks the lock file and removes the side directory
        // it lives in, while others are opening, locking and creating them
        // again. flock(2) conflicts between open file descriptions, so
        // threads of one process contend as processes would. The witness is
        // a counter only a holder touches: two holders at once (each on its
        // own inode of "the" lock) would show it above one.
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("games/hs"));
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("games"))));
        std::atomic<int> inside{0}, overlaps{0}, taken{0}, refused{0};
        std::mutex unexpectedMutex;
        QStringList unexpected;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        std::vector<std::thread> threads;
        for (int t = 0; t < 6; ++t)
            threads.emplace_back([&, t] {
                while (std::chrono::steady_clock::now() < deadline) {
                    auto lock = InstallLock::acquire(game, t % 2 ? LockPurpose::Install : LockPurpose::Repair, QStringLiteral("thread"));
                    if (!lock.ok()) {
                        if (lock.failure().kind == LaunchError::InstallRunning) {
                            ++refused;
                        } else {
                            const std::lock_guard guard(unexpectedMutex);
                            unexpected.append(lock.failure().message);
                        }
                        continue;
                    }
                    if (inside.fetch_add(1) != 0)
                        ++overlaps;
                    ++taken;
                    // The holder's lock file is the one at the path.
                    struct stat named{};
                    if (::lstat(QFile::encodeName(lockPathOf(game)).constData(), &named) != 0) {
                        const std::lock_guard guard(unexpectedMutex);
                        unexpected.append(QStringLiteral("a holder's lock file has no name"));
                    }
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                    inside.fetch_sub(1);
                    std::optional<InstallLock> held = std::move(lock).value();
                    held.reset();
                }
            });
        for (std::thread &thread : threads)
            thread.join();
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected.mid(0, 5).join(QLatin1String("; "))));
        QCOMPARE(overlaps.load(), 0);
        QVERIFY2(taken.load() > 100, qPrintable(QString::number(taken.load())));
        QVERIFY(refused.load() > 0);
        // The last release removed the file and the directory.
        QVERIFY(!QFileInfo::exists(sideDirectoryOf(game)));
    }

    void aLockOfADeadProcessIsTakenOver()
    {
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("hs"));
        // Another process holds the file's flock (util-linux flock(1)), as a
        // Tavern would; while it lives the lock is refused.
        QDir().mkpath(sideDirectoryOf(game));
        writeFile(lockPathOf(game), R"({"pid": 999999, "purpose": "install", "command": "tavern install", "since": "earlier"})");
        QProcess holder;
        holder.start(QStringLiteral("flock"), {QStringLiteral("--nonblock"), QStringLiteral("--no-fork"), lockPathOf(game), QStringLiteral("sleep"), QStringLiteral("30")});
        QVERIFY(holder.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(currentLockHolder(game).has_value(), 5000);
        auto refused = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY(!refused.ok());
        QCOMPARE(refused.failure().kind, LaunchError::InstallRunning);
        QVERIFY2(refused.failure().message.contains(QStringLiteral("pid 999999")), qPrintable(refused.failure().message));
        // Killed: the kernel drops the flock, the file stays, and the next
        // acquire takes it over and says whose it was.
        ::kill(pid_t(holder.processId()), SIGKILL);
        QVERIFY(holder.waitForFinished());
        QVERIFY(QFileInfo::exists(lockPathOf(game)));
        QVERIFY(!currentLockHolder(game));
        auto taken = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY(taken.ok());
        QVERIFY(taken->tookOver());
        QCOMPARE(taken->tookOver()->pid, 999999);
        QCOMPARE(taken->tookOver()->purpose, LockPurpose::Install);
        QVERIFY(readAll(lockPathOf(game)).contains(QStringLiteral("\"pid\":%1").arg(::getpid()).toUtf8()));
    }

    void aGameThatOutlivesItsTavernKeepsTheLock()
    {
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("hs"));
        QProcess fakeGame;
        fakeGame.start(QStringLiteral("sleep"), {QStringLiteral("30")});
        QVERIFY(fakeGame.waitForStarted());
        {
            auto playing = InstallLock::acquire(game, LockPurpose::Play, QStringLiteral("tavern launch"));
            QVERIFY(playing.ok());
            QVERIFY(playing->setGameProcess(fakeGame.processId()).ok());
            // Tavern "dies": the descriptor closes without the release, as
            // after a SIGKILL.
            const QByteArray record = readAll(lockPathOf(game));
            QVERIFY(record.contains(QStringLiteral("\"gamePid\":%1").arg(fakeGame.processId()).toUtf8()));
            QVERIFY(record.contains("\"gameStart\":\""));
            std::optional<InstallLock> keep = std::move(playing).value();
            keep.reset();
            writeFile(lockPathOf(game), record);
        }
        // Nobody holds the flock, but the game it names still runs.
        auto refused = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY(!refused.ok());
        QCOMPARE(refused.failure().kind, LaunchError::GameRunning);
        QVERIFY(currentLockHolder(game).has_value());
        // A different process start time under the same pid is not the game.
        QByteArray reused = readAll(lockPathOf(game));
        reused.replace("\"gameStart\":\"", "\"gameStart\":\"1");
        writeFile(lockPathOf(game), reused);
        QVERIFY(!currentLockHolder(game));
        writeFile(lockPathOf(game), readAll(lockPathOf(game)).replace("\"gameStart\":\"1", "\"gameStart\":\""));
        const qint64 gamePid = fakeGame.processId();
        fakeGame.kill();
        QVERIFY(fakeGame.waitForFinished());
        auto taken = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY(taken.ok());
        QCOMPARE(taken->tookOver()->gamePid, gamePid);
    }

    // The game a killed Tavern left running ends, and nothing collects it:
    // its Tavern is gone, and the process that took it over may never call
    // wait(2) (process 1 of a container that is not an init). The zombie
    // still answers kill(2) and keeps its start time, but the game has
    // ended: the lock is free. Here the test is the parent and does not
    // collect it until the end.
    void aGameLeftAsAZombieDoesNotKeepTheLock()
    {
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("hs"));
        const pid_t fakeGame = ::fork();
        QVERIFY(fakeGame >= 0);
        if (fakeGame == 0) {
            for (;;)
                ::pause();
        }
        auto collect = qScopeGuard([fakeGame] {
            ::kill(fakeGame, SIGKILL);
            ::waitpid(fakeGame, nullptr, 0);
        });
        {
            auto playing = InstallLock::acquire(game, LockPurpose::Play, QStringLiteral("tavern launch"));
            QVERIFY(playing.ok());
            QVERIFY(playing->setGameProcess(fakeGame).ok());
            playing->leaveForGame();
        }
        QVERIFY(currentLockHolder(game).has_value());
        QCOMPARE(InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install")).failure().kind, LaunchError::GameRunning);
        QVERIFY(::kill(fakeGame, SIGKILL) == 0);
        // Ended and left uncollected: WNOWAIT waits without collecting.
        siginfo_t info{};
        QVERIFY(::waitid(P_PID, id_t(fakeGame), &info, WEXITED | WNOWAIT) == 0);
        QVERIFY(::kill(fakeGame, 0) == 0);
        QVERIFY(processIsZombie(fakeGame));
        QVERIFY(!processExists(fakeGame));
        QVERIFY(!currentLockHolder(game));
        auto taken = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY2(taken.ok(), taken.ok() ? "" : qPrintable(taken.failure().message));
        QVERIFY(taken->tookOver());
        QCOMPARE(taken->tookOver()->gamePid, qint64(fakeGame));
        // Still uncollected: the verdict did not depend on its parent.
        QVERIFY(processIsZombie(fakeGame));
    }

    void aForeignLockFileIsLeftAlone()
    {
        // A file "lock" in the side directory that is not
        // a lock record (someone's own file under that name) is neither
        // truncated nor removed; acquire refuses and leaves it.
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("hs"));
        QVERIFY(QDir().mkpath(sideDirectoryOf(game)));
        const QByteArray foreign = "the combination of my bike lock\n";
        writeFile(lockPathOf(game), foreign);
        {
            auto refused = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY2(!refused.ok(), "a foreign file was taken as the lock");
            QCOMPARE(refused.failure().kind, LaunchError::FileError);
        }
        QCOMPARE(readAll(lockPathOf(game)), foreign);
        // Release removes only the lock file it holds: an entry that took
        // the name meanwhile stays.
        QVERIFY(QFile::remove(lockPathOf(game)));
        {
            auto held = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY(held.ok());
            const QString other = sideDirectoryOf(game) + QStringLiteral("/other");
            writeFile(other, foreign);
            QVERIFY(::rename(QFile::encodeName(other).constData(), QFile::encodeName(lockPathOf(game)).constData()) == 0);
        }
        QCOMPARE(readAll(lockPathOf(game)), foreign);
    }

    void aLockFileWithoutARecordIsNotTaverns()
    {
        // A file "lock" that holds no lock record, only
        // whitespace, is someone's own file: neither truncated nor removed.
        // A file of no bytes (an earlier Tavern killed between making and
        // writing it) holds nothing to lose and is taken over. A new lock
        // holds its record from the moment it has its name.
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("hs"));
        QVERIFY(QDir().mkpath(sideDirectoryOf(game)));
        const QByteArray blank = "  \n\t\n";
        writeFile(lockPathOf(game), blank);
        {
            auto refused = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY2(!refused.ok(), "a file of whitespace was taken as the lock");
            QCOMPARE(refused.failure().kind, LaunchError::FileError);
        }
        QCOMPARE(readAll(lockPathOf(game)), blank);
        writeFile(lockPathOf(game), QByteArray());
        {
            auto taken = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY2(taken.ok(), taken.ok() ? "" : qPrintable(taken.failure().message));
        }
        QVERIFY(!QFileInfo::exists(lockPathOf(game)));
        // Born with its record: no moment shows an empty file at the name.
        std::atomic<bool> stop{false};
        std::atomic<int> emptySeen{0}, seen{0};
        std::thread watcher([&] {
            const QByteArray path = QFile::encodeName(lockPathOf(game));
            while (!stop) {
                const int fd = ::open(path.constData(), O_RDONLY | O_CLOEXEC);
                if (fd < 0)
                    continue;
                struct stat status{};
                if (::fstat(fd, &status) == 0) {
                    ++seen;
                    if (status.st_size == 0)
                        ++emptySeen;
                }
                ::close(fd);
            }
        });
        for (int i = 0; i < 300; ++i) {
            auto held = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY(held.ok());
        }
        stop = true;
        watcher.join();
        QVERIFY(seen.load() > 0);
        QCOMPARE(emptySeen.load(), 0);
    }

    void theLockGoesNoFurtherThanItsSideDirectory()
    {
        // For the lock: the side directory is a link to
        // a directory of mine, or a mount point. The lock is refused and
        // nothing is made, truncated or removed in that directory.
        QTemporaryDir root;
        const QString game = root.filePath(QStringLiteral("games/hs"));
        const QString mine = root.filePath(QStringLiteral("mine"));
        writeFile(mine + QStringLiteral("/letter.txt"), "dear\n");
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("games"))));
        QVERIFY(QFile::link(mine, sideDirectoryOf(game)));
        {
            auto refused = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY2(!refused.ok(), "the lock followed a link at the side directory");
            QVERIFY(!QFileInfo::exists(mine + QStringLiteral("/lock")));
        }
        QCOMPARE(QDir(mine).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{QStringLiteral("letter.txt")});
        QVERIFY(QFileInfo(sideDirectoryOf(game)).isSymLink());
        QVERIFY(!currentLockHolder(game));

        // A bind mount there (in a mount namespace of a child process).
        QVERIFY(QFile::remove(sideDirectoryOf(game)));
        QVERIFY(QDir().mkpath(sideDirectoryOf(game)));
        const QByteArray mountPoint = QFile::encodeName(sideDirectoryOf(game));
        const QByteArray source = QFile::encodeName(mine);
        const QByteArray gamePath = QFile::encodeName(game);
        const uid_t uid = ::getuid();
        const gid_t gid = ::getgid();
        const pid_t child = ::fork();
        QVERIFY(child >= 0);
        if (child == 0) {
            auto put = [](const char *path, const QByteArray &text) {
                const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
                const bool done = fd >= 0 && ::write(fd, text.constData(), std::size_t(text.size())) == text.size();
                if (fd >= 0)
                    ::close(fd);
                return done;
            };
            if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0 || !put("/proc/self/setgroups", "deny")
                || !put("/proc/self/uid_map", QByteArray::number(uid) + ' ' + QByteArray::number(uid) + " 1")
                || !put("/proc/self/gid_map", QByteArray::number(gid) + ' ' + QByteArray::number(gid) + " 1")
                || ::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0
                || ::mount(source.constData(), mountPoint.constData(), nullptr, MS_BIND, nullptr) != 0)
                ::_exit(77);
            auto lock = InstallLock::acquire(QFile::decodeName(gamePath), LockPurpose::Install, QStringLiteral("tavern install"));
            struct stat status{};
            const bool made = ::stat((source + "/lock").constData(), &status) == 0;
            ::_exit(lock.ok() ? 1 : made ? 2 : 0);
        }
        int status = 0;
        while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
        const int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (code == 77)
            QSKIP("this system does not let a user make a mount namespace");
        QCOMPARE(code, 0);
        QCOMPARE(QDir(mine).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{QStringLiteral("letter.txt")});
    }

    void theLockMakesNothingAboveItsSideDirectory()
    {
        // A folder that is not there (moved away, deleted) is not made
        // again by taking the lock of a game directory in it.
        QTemporaryDir root;
        const QString folder = root.filePath(QStringLiteral("moved-away"));
        const QString game = folder + QStringLiteral("/hearthstone");
        {
            auto refused = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY2(!refused.ok(), "the lock of a game directory in a missing folder was taken");
            QCOMPARE(refused.failure().kind, LaunchError::FileError);
        }
        QVERIFY2(!QFileInfo::exists(folder), "taking the lock made the folder again");
        // With the folder there, the side directory is made and goes again.
        QVERIFY(QDir().mkpath(folder));
        {
            auto held = InstallLock::acquire(game, LockPurpose::Install, QStringLiteral("tavern install"));
            QVERIFY(held.ok());
            QVERIFY(QFileInfo(sideDirectoryOf(game)).isDir());
        }
        QVERIFY(!QFileInfo::exists(sideDirectoryOf(game)));
    }

    // --- the launch check: token and client.config -----------------------
    void aMissingTokenLinkIsPutBack()
    {
        // A saved login and one the game reads are two
        // facts. With the login saved beside the game directory but the
        // link in it gone, the launch check puts Tavern's link back (no new
        // login needed); a link of someone else's at that name is reported
        // and left as it is.
        QTemporaryDir root;
        const QString game = makeFakeGame(root.path(), "exit 0\n");
        QVERIFY(tavern::test::writeGameVersion(game, "6000.3.11f1"));
        auto token = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-LINK");
        QVERIFY(token.ok());
        // Saved for this process's user: only a file that decrypts for it
        // is a login the game reads.
        QVERIFY(game::writeTokenFile(profileFor(game, root.path(), currentUser().constData()), token.value()).ok());
        const QString link = game + QStringLiteral("/token");
        QVERIFY(QFile::remove(link));
        auto tokenProblems = [](const PreflightReport &report) {
            QStringList found;
            for (const LaunchFailure &problem : report.problems)
                if (problem.kind == LaunchError::TokenMissing)
                    found << problem.message;
            return found;
        };
        PreflightReport report = checkLaunchable(game, LaunchPurpose::Play);
        QVERIFY(report.tokenPresent);
        QCOMPARE(tokenProblems(report), QStringList());
        QCOMPARE(QFile::symLinkTarget(link), QFileInfo(game::tokenStorePath(game)).absoluteFilePath());
        QVERIFY(!readAll(link).isEmpty());
        // Someone else's link there.
        QVERIFY(QFile::remove(link));
        writeFile(root.filePath(QStringLiteral("other")), "not the login\n");
        QVERIFY(QFile::link(root.filePath(QStringLiteral("other")), link));
        report = checkLaunchable(game, LaunchPurpose::Play);
        QVERIFY(!report.tokenPresent);
        QCOMPARE(tokenProblems(report).size(), 1);
        QCOMPARE(QFile::symLinkTarget(link), root.filePath(QStringLiteral("other")));
    }

    void aLoginReachesTheGameOnlyWhenItDecrypts()
    {
        // A file of a token's size that does
        // not decrypt to a login of this user is no saved login, at either
        // place; and something that is not Tavern's at <game>/token is a
        // problem for the self-test too (the installer's up-to-date
        // decision and verify use that check).
        QTemporaryDir root;
        const QString game = makeFakeGame(root.path(), "exit 0\n");
        QVERIFY(tavern::test::writeGameVersion(game, "6000.3.11f1"));
        const QString link = game + QStringLiteral("/token");
        const auto tokenProblems = [](const PreflightReport &report) {
            QStringList found;
            for (const LaunchFailure &problem : report.problems)
                if (problem.kind == LaunchError::TokenMissing)
                    found << problem.message;
            return found;
        };
        // Beside the game directory, 32 bytes of nothing, with Tavern's link.
        writeFile(game::tokenStorePath(game), QByteArray(32, 'x'));
        QVERIFY(QFile::link(QString::fromUtf8(game::tokenLinkText(game)), link));
        PreflightReport report = checkLaunchable(game, LaunchPurpose::Play);
        QVERIFY2(!report.tokenPresent, "32 bytes that decrypt to nothing were taken for a login");
        QCOMPARE(tokenProblems(report).size(), 1);
        // In the game directory, the same.
        QVERIFY(QFile::remove(link));
        QVERIFY(QFile::remove(game::tokenStorePath(game)));
        writeFile(link, QByteArray(32, 'x'));
        report = checkLaunchable(game, LaunchPurpose::Play);
        QVERIFY2(!report.tokenPresent, "32 bytes that decrypt to nothing were taken for a login");
        QCOMPARE(tokenProblems(report).size(), 1);
        QCOMPARE(readAll(link), QByteArray(32, 'x'));
        // A link of someone else's: a problem for the self-test as well.
        QVERIFY(QFile::remove(link));
        writeFile(root.filePath(QStringLiteral("other")), "not the login\n");
        QVERIFY(QFile::link(root.filePath(QStringLiteral("other")), link));
        report = checkLaunchable(game, LaunchPurpose::SelfTest);
        QCOMPARE(tokenProblems(report).size(), 1);
        QCOMPARE(QFile::symLinkTarget(link), root.filePath(QStringLiteral("other")));
    }

    void anInspectionChangesNothing()
    {
        // The check of tavern verify --no-repair and
        // tavern launch --check reports a missing token link without
        // putting it back, and does not wait for the token lock.
        QTemporaryDir root;
        const QString game = makeFakeGame(root.path(), "exit 0\n");
        QVERIFY(tavern::test::writeGameVersion(game, "6000.3.11f1"));
        auto token = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-INSPECT");
        QVERIFY(token.ok());
        QVERIFY(game::writeTokenFile(profileFor(game, root.path(), currentUser().constData()), token.value()).ok());
        const QString link = game + QStringLiteral("/token");
        QVERIFY(QFile::remove(link));
        const int held = ::open(QFile::encodeName(root.path()).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        QVERIFY(held >= 0 && ::flock(held, LOCK_EX) == 0);
        const auto release = qScopeGuard([held] { ::close(held); });
        for (const LaunchPurpose purpose : {LaunchPurpose::Play, LaunchPurpose::SelfTest}) {
            const PreflightReport report = checkLaunchable(game, purpose, PreflightMode::Inspect);
            QVERIFY(report.tokenPresent);
            QVERIFY(report.tokenLinkMissing);
            for (const LaunchFailure &problem : report.problems)
                QVERIFY2(problem.kind != LaunchError::TokenMissing, qPrintable(problem.message));
            QVERIFY2(!QFileInfo(link).isSymLink(), "an inspection put the link back");
        }
    }

    void aClientConfigMustMatchTheInstall()
    {
        // client.config's four managed entries must be
        // there once each with the values the installer writes for the
        // installed region and locale (.tavern/install.json); any Aurora.Env
        // that is merely not empty is not enough.
        QTemporaryDir root;
        const QString game = makeFakeGame(root.path(), "exit 0\n");
        QVERIFY(tavern::test::writeGameVersion(game, "6000.3.11f1"));
        writeFile(game + QStringLiteral("/.tavern/install.json"), R"({"format": 1, "region": "eu", "locale": "enUS", "files": []})");
        const QString config = game::clientConfigPath(game);
        auto configProblems = [&] {
            QStringList found;
            for (const LaunchFailure &problem : checkLaunchable(game, LaunchPurpose::SelfTest).problems)
                if (problem.kind == LaunchError::ClientConfigInvalid || problem.kind == LaunchError::ClientConfigMissing)
                    found << problem.message;
            return found;
        };
        auto generated = [](game::Region region, QStringView locale) { return game::clientConfigText(region, locale, {}).value(); };
        const QByteArray good = generated(game::Region::Eu, u"enUS");
        writeFile(config, good + "Aurora.Port=1119\n");
        QCOMPARE(configProblems(), QStringList());
        QCOMPARE(checkLaunchable(game, LaunchPurpose::SelfTest).battleNetHost, QStringLiteral("eu.actual.battle.net"));
        const QList<std::pair<const char *, QByteArray>> broken = {
            {"an unreachable host alone", "Aurora.Env=offline.invalid\n"},
            {"another region", generated(game::Region::Us, u"enUS")},
            {"another locale", generated(game::Region::Eu, u"deDE")},
            {"a managed key missing", QByteArray(good).replace("Aurora.ClientCheck=false\n", "")},
            {"a managed key twice", good + "aurora.env = us.actual.battle.net\n"},
            {"a wrong managed value", QByteArray(good).replace("Aurora.Env.Override=1", "Aurora.Env.Override=0")},
        };
        for (const auto &[what, text] : broken) {
            writeFile(config, text);
            QVERIFY2(configProblems().size() == 1, what);
        }
        // Without an install state (a game copied by hand), only values the
        // game knows pass.
        QVERIFY(QFile::remove(game + QStringLiteral("/.tavern/install.json")));
        writeFile(config, generated(game::Region::Kr, u"koKR"));
        QCOMPARE(configProblems(), QStringList());
        writeFile(config, "Aurora.Env=offline.invalid\n");
        QCOMPARE(configProblems().size(), 1);
    }

    void selfTestIsRefusedWhileTheGameIsPlayed()
    {
        QTemporaryDir root;
        const QString game = makeFakeGame(root.path(), "exit 0\n");
        auto playing = InstallLock::acquire(game, LockPurpose::Play, QStringLiteral("tavern launch"));
        QVERIFY(playing.ok());
        SelfTestOptions options;
        options.gameDirectory = game;
        options.workDirectory = root.filePath(QStringLiteral("work"));
        const SelfTestResult result = runSelfTest(options);
        QVERIFY(result.refused);
        QCOMPARE(result.refused->kind, LaunchError::GameRunning);
        QVERIFY(result.attempts.empty());
        QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("work"))));
        // The command: status 1 and the kind in the JSON error.
        QString outText, errText;
        QTextStream out(&outText), err(&errText);
        QCOMPARE(runSelftestCommand({QStringLiteral("--game-dir"), game}, true, out, err), 1);
        err.flush();
        const QJsonObject error = QJsonDocument::fromJson(errText.trimmed().toUtf8()).object();
        QCOMPARE(error.value(QStringLiteral("kind")).toString(), QStringLiteral("game-running"));
        // And launch is refused too, before any check.
        errText.clear();
        QCOMPARE(runLaunchCommand({QStringLiteral("--game-dir"), game}, true, out, err), 1);
        err.flush();
        QCOMPARE(QJsonDocument::fromJson(errText.trimmed().toUtf8()).object().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("game-running"));
    }
};

QTEST_GUILESS_MAIN(TestLaunch)
#include "tst_launch.moc"
