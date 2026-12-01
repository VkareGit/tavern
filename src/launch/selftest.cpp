// SPDX-License-Identifier: GPL-3.0-or-later
// See selftest.h for the sources.

#include "selftest.h"

#include "installlock.h"

#include "clientconfig.h"
#include "gameprofile.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <functional>
#include <optional>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace tavern::launch {

namespace testing {
// For the tests only (tests/launch declares it): called at named moments of
// moveDirectoryTree ("written" with the copy's path, before it is read
// back; "verified", before the source is removed).
std::function<void(QStringView, const QString &)> moveCheckpoint;
} // namespace testing

namespace {

// A sandbox user name: what the game derives the token key from
// (src/game/tokencipher.h). No token is ever encrypted for it.
constexpr char sandboxUser[] = "tavern-selftest";
constexpr int pollMs = 100;

QStringList gameLogsIn(const QString &gameDir)
{
    return QDir(gameDir + QStringLiteral("/Logs")).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
}

// Reads what was appended to a file since the last call, in whole lines.
class LineFollower {
public:
    explicit LineFollower(QString path) : m_path(std::move(path)) {}

    // New complete lines; `grew` tells whether any byte arrived.
    QStringList poll(bool *grew)
    {
        *grew = false;
        QFile file(m_path);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        if (file.size() < m_offset)  // replaced: start over
            m_offset = 0;
        if (!file.seek(m_offset))
            return {};
        const QByteArray chunk = file.read(4 * 1024 * 1024);
        if (chunk.isEmpty())
            return {};
        *grew = true;
        m_offset += chunk.size();
        m_pending += chunk;
        QStringList lines;
        qsizetype start = 0;
        for (qsizetype end = m_pending.indexOf('\n'); end >= 0; end = m_pending.indexOf('\n', start)) {
            lines.append(QString::fromUtf8(m_pending.sliced(start, end - start)).trimmed());
            start = end + 1;
        }
        m_pending.remove(0, start);
        return lines;
    }

private:
    QString m_path;
    qint64 m_offset = 0;
    QByteArray m_pending;
};

struct AttemptPlan {
    LaunchSpec spec;
    int timeoutSeconds = 90;
    int stallSeconds = 20;
    int settleMs = 2000;
    std::chrono::milliseconds stopGrace{10000};
    std::function<void(qint64)> onStarted;
};

// One entry of a source tree that was copied and checked: what it was
// when it was read, so it is removed only while it still is.
struct Copied {
    QString path;
    bool directory = false;
    dev_t device = 0;
    ino_t inode = 0;
    off_t size = 0;
    struct timespec modified {};
};

// Copies the tree at `from` into the new directory `to`, each file read
// back and compared in pieces of 1 MiB (never two whole copies of a large
// log in memory); false at the first part that is not a
// plain file or directory or does not copy. `copied` gets every source
// entry copied, in an order a removal can take them (a directory after what
// is in it).
bool copyTreeChecked(const QString &from, const QString &to, QString *why, std::vector<Copied> &copied)
{
    constexpr qint64 piece = 1 << 20;
    struct stat info {};
    if (::lstat(QFile::encodeName(from).constData(), &info) != 0) {
        *why = QStringLiteral("%1 cannot be read").arg(from);
        return false;
    }
    if (S_ISREG(info.st_mode)) {
        QFile source(from);
        QFile copy(to);
        if (!source.open(QIODevice::ReadOnly) || !copy.open(QIODevice::NewOnly | QIODevice::WriteOnly)) {
            *why = QStringLiteral("%1 cannot be copied").arg(from);
            return false;
        }
        // The bytes it had when it was looked at; what a log gains after
        // that is not copied, and the removal below sees it and leaves it.
        qint64 total = 0;
        while (total < info.st_size) {
            const QByteArray bytes = source.read(std::min<qint64>(piece, info.st_size - total));
            if (bytes.isEmpty()) {
                *why = QStringLiteral("%1 changed while it was copied").arg(from);
                return false;
            }
            if (copy.write(bytes) != bytes.size()) {
                *why = QStringLiteral("%1 cannot be written").arg(to);
                return false;
            }
            total += bytes.size();
        }
        if (!copy.flush()) {
            *why = QStringLiteral("%1 cannot be written").arg(to);
            return false;
        }
        copy.close();
        if (testing::moveCheckpoint)
            testing::moveCheckpoint(u"written", to);
        QFile check(to);
        if (!check.open(QIODevice::ReadOnly) || check.size() != info.st_size || !source.seek(0)) {
            *why = QStringLiteral("the copy of %1 differs from it").arg(from);
            return false;
        }
        for (qint64 at = 0; at < info.st_size; at += piece) {
            const qint64 length = std::min(piece, info.st_size - at);
            if (check.read(length) != source.read(length)) {
                *why = QStringLiteral("the copy of %1 differs from it").arg(from);
                return false;
            }
        }
        copied.push_back(Copied{from, false, info.st_dev, info.st_ino, info.st_size, info.st_mtim});
        return true;
    }
    if (!S_ISDIR(info.st_mode)) {
        *why = QStringLiteral("%1 is not a plain file or directory").arg(from);
        return false;
    }
    if (!QDir().mkdir(to)) {
        *why = QStringLiteral("%1 cannot be made").arg(to);
        return false;
    }
    const QStringList entries = QDir(from).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QString &entry : entries)
        if (!copyTreeChecked(from + u'/' + entry, to + u'/' + entry, why, copied))
            return false;
    copied.push_back(Copied{from, true, info.st_dev, info.st_ino, 0, {}});
    return true;
}

// Removes the source entries that were copied, each only while it is still
// what was copied (the same file, size and modification time; a directory
// only once it is empty). What it leaves, with the reason, goes to `left`.
void removeCopied(const std::vector<Copied> &copied, QStringList *left)
{
    for (const Copied &entry : copied) {
        const QByteArray path = QFile::encodeName(entry.path);
        struct stat now {};
        if (::lstat(path.constData(), &now) != 0)
            continue;
        if (now.st_dev != entry.device || now.st_ino != entry.inode) {
            left->append(entry.path + QStringLiteral(" (replaced since it was copied)"));
        } else if (entry.directory) {
            if (::rmdir(path.constData()) != 0)
                left->append(entry.path + QStringLiteral(" (holds entries made after the copy)"));
        } else if (now.st_size != entry.size || now.st_mtim.tv_sec != entry.modified.tv_sec
                   || now.st_mtim.tv_nsec != entry.modified.tv_nsec) {
            left->append(entry.path + QStringLiteral(" (written to after it was copied)"));
        } else if (::unlink(path.constData()) != 0) {
            left->append(entry.path + QStringLiteral(" (cannot be removed)"));
        }
    }
}

} // namespace

bool moveDirectoryTree(const QString &from, const QString &to, QString *why, bool tryRename)
{
    QString reason;
    if (QFileInfo::exists(to) || QFileInfo(to).isSymLink()) {
        reason = QStringLiteral("%1 is there already").arg(to);
    } else if (tryRename && QDir().rename(from, to)) {
        return true;
    } else {
        std::vector<Copied> copied;
        if (copyTreeChecked(from, to, &reason, copied)) {
            if (testing::moveCheckpoint)
                testing::moveCheckpoint(u"verified", from);
            // The copy is whole and checked: it stays. From the source only
            // what was copied goes, and only while it is unchanged; what
            // came or changed since stays where it is and is reported.
            QStringList left;
            removeCopied(copied, &left);
            if (!left.isEmpty() && why)
                *why = QStringLiteral("%1 was copied, but %2 entries were left in it: %3")
                           .arg(from)
                           .arg(left.size())
                           .arg(left.join(QStringLiteral(", ")).left(2000));
            return true;
        }
        // What was copied goes; the source stays as it was.
        QDir(to).removeRecursively();
    }
    if (why)
        *why = reason;
    return false;
}

namespace {

// Moves the game's log directories in `names` from <game>/Logs into
// `target`, and removes <game>/Logs when it did not exist before and is
// empty now. Returns where each one is now (its old path when it could not
// be moved).
QStringList moveGameLogs(const QString &gameDir, const QStringList &names, const QString &target, bool logsExisted)
{
    QStringList now;
    const QString logs = gameDir + QStringLiteral("/Logs");
    if (!names.isEmpty())
        QDir().mkpath(target);
    for (const QString &name : names) {
        const QString from = logs + u'/' + name;
        const QString to = target + u'/' + name;
        // Usually another file system (the work directory is in /tmp): the
        // whole tree is copied and checked before anything is removed.
        QString why;
        const bool moved = moveDirectoryTree(from, to, &why);
        if (!moved)
            qWarning().noquote() << "selftest: the game's log directory" << from << "stays where it is:" << why;
        else if (!why.isEmpty())
            qWarning().noquote() << "selftest: the game's log directory" << from << "moved to" << to << "in part:" << why;
        now.append(moved ? to : from);
    }
    if (!logsExisted)
        QDir().rmdir(logs);
    return now;
}

SelfTestAttempt runAttempt(const AttemptPlan &plan)
{
    SelfTestAttempt attempt;
    attempt.stages = selfTestStages();
    QFile::remove(plan.spec.playerLog);

    GameProcess process(plan.spec);
    LineFollower follower(plan.spec.playerLog);
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(pollMs);

    bool decided = false;
    qint64 lastGrowthMs = 0;
    qint64 settleUntil = -1;
    std::optional<ExitReport> exit;

    auto decide = [&] {
        if (decided)
            return;
        decided = true;
        process.stop(plan.stopGrace);
    };
    auto reached = [&](const char *name) {
        for (const StageTime &stage : attempt.stages)
            if (stage.name == QLatin1String(name))
                return stage.ms >= 0;
        return false;
    };

    auto check = [&] {
        const qint64 now = process.elapsedMs();
        bool grew = false;
        for (const QString &line : follower.poll(&grew)) {
            if (line.isEmpty())
                continue;
            attempt.lastLine = line;
            for (StageTime &stage : attempt.stages)
                if (stage.ms < 0 && line.contains(stage.marker))
                    stage.ms = now;
            if (attempt.firstError.isEmpty()) {
                for (const QString &marker : failureMarkers()) {
                    if (line.contains(marker)) {
                        attempt.firstError = line;
                        break;
                    }
                }
            }
        }
        if (grew)
            lastGrowthMs = now;
        if (decided)
            return;
        if (!attempt.firstError.isEmpty()) {
            decide();
        } else if (reached("login")) {
            // Keep reading a moment: a crash right after the last stage is a failure.
            if (settleUntil < 0)
                settleUntil = now + plan.settleMs;
            else if (now >= settleUntil)
                decide();
        } else if (!reached("startup") && now - lastGrowthMs > qint64(plan.stallSeconds) * 1000) {
            attempt.stalled = true;
            decide();
        } else if (now > qint64(plan.timeoutSeconds) * 1000) {
            attempt.timedOut = true;
            decide();
        }
    };

    QObject::connect(&poll, &QTimer::timeout, &loop, check);
    QObject::connect(&process, &GameProcess::started, &loop, [&](qint64 pid) {
        if (plan.onStarted)
            plan.onStarted(pid);
        poll.start();
    });
    QObject::connect(&process, &GameProcess::finished, &loop, [&](const ExitReport &report) {
        check();  // the last lines before the end
        exit = report;
        loop.quit();
    });
    QObject::connect(&process, &GameProcess::failedToStart, &loop, [&](const LaunchFailure &failure) {
        attempt.startFailure = failure.message;
        loop.quit();
    });

    if (auto started = process.start(); !started) {
        attempt.startFailure = started.failure().message;
        return attempt;
    }
    loop.exec();
    poll.stop();
    if (exit)
        attempt.exit = *exit;
    return attempt;
}

const StageTime *stageNamed(const SelfTestAttempt &attempt, const char *name)
{
    for (const StageTime &stage : attempt.stages)
        if (stage.name == QLatin1String(name))
            return &stage;
    return nullptr;
}

bool allStagesInOrder(const SelfTestAttempt &attempt)
{
    qint64 previous = -1;
    for (const StageTime &stage : attempt.stages) {
        if (stage.ms < 0 || stage.ms < previous)
            return false;
        previous = stage.ms;
    }
    return true;
}

QString lastStageReached(const SelfTestAttempt &attempt)
{
    QString last = QStringLiteral("none");
    for (const StageTime &stage : attempt.stages)
        if (stage.ms >= 0)
            last = stage.name;
    return last;
}

// The verdict of one attempt, without the retry rule.
SelfTestResult::Verdict judge(const SelfTestAttempt &attempt, QString *reason)
{
    using V = SelfTestResult::Verdict;
    if (!attempt.startFailure.isEmpty()) {
        *reason = attempt.startFailure;
        return V::Failed;
    }
    if (!attempt.firstError.isEmpty()) {
        *reason = QStringLiteral("the log shows a failure after stage %1").arg(lastStageReached(attempt));
        return V::Failed;
    }
    if (attempt.stalled) {
        *reason = QStringLiteral("no log output before the startup stage (the audio set-up hang)");
        return V::Inconclusive;
    }
    if (attempt.exit.outcome != ExitReport::Outcome::Stopped) {
        *reason = attempt.exit.signal != 0
                      ? QStringLiteral("the game ended by itself with signal %1 after stage %2").arg(attempt.exit.signal).arg(lastStageReached(attempt))
                      : QStringLiteral("the game ended by itself with status %1 after stage %2").arg(attempt.exit.exitCode).arg(lastStageReached(attempt));
        return V::Failed;
    }
    if (allStagesInOrder(attempt)) {
        *reason = QStringLiteral("every stage of a healthy start was reached in order");
        return V::Passed;
    }
    const StageTime *battlenet = stageNamed(attempt, "battlenet");
    if (battlenet && battlenet->ms >= 0) {
        *reason = QStringLiteral("the game reached the Battle.net stage but Battle.net did not answer in time (no network?)");
        return V::Inconclusive;
    }
    *reason = QStringLiteral("the game did not reach the Battle.net stage; it stopped after stage %1").arg(lastStageReached(attempt));
    return V::Failed;
}

// The first failure line, or failing that a line that names an exception
// or an error, from a log tail.
QString firstErrorIn(const QString &text)
{
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &marker : failureMarkers())
        for (const QString &line : lines)
            if (line.contains(marker))
                return line;
    static const QRegularExpression error(QStringLiteral("Exception|\\bERROR\\b|\\bError\\b|error:"));
    // Every headless run prints this (no sound server is passed to the
    // game, on purpose), so it never explains a failure.
    static const QLatin1StringView noSound("FMOD failed to initialize the output device");
    for (const QString &line : lines)
        if (error.match(line).hasMatch() && !line.contains(noSound))
            return line;
    return {};
}

QJsonArray toJsonArray(const QStringList &list)
{
    return QJsonArray::fromStringList(list);
}

} // namespace

const std::vector<StageTime> &selfTestStages()
{
    static const std::vector<StageTime> stages{
        {QStringLiteral("engine"), QStringLiteral("Initialize engine version: "), -1},
        {QStringLiteral("assemblies"), QStringLiteral("- Loaded All Assemblies"), -1},
        {QStringLiteral("startup"), QStringLiteral("[Startup] Startup stage Start"), -1},
        {QStringLiteral("battlenet"), QStringLiteral("[Startup] Startup stage ConnectingToBattlenet"), -1},
        {QStringLiteral("login"), QStringLiteral("[Login] Failed to get token to respond to login challenge"), -1},
    };
    return stages;
}

const QStringList &failureMarkers()
{
    static const QStringList markers{QStringLiteral("Caught fatal signal"), QStringLiteral("DllNotFoundException"),
                                     QStringLiteral("EntryPointNotFoundException"), QStringLiteral("Crash!!!")};
    return markers;
}

QString nameOf(SelfTestResult::Verdict verdict)
{
    switch (verdict) {
    case SelfTestResult::Verdict::Passed: return QStringLiteral("passed");
    case SelfTestResult::Verdict::Failed: return QStringLiteral("failed");
    case SelfTestResult::Verdict::Inconclusive: return QStringLiteral("inconclusive");
    }
    return QStringLiteral("unknown");
}

int exitStatusOf(SelfTestResult::Verdict verdict)
{
    switch (verdict) {
    case SelfTestResult::Verdict::Passed: return 0;
    case SelfTestResult::Verdict::Failed: return 1;
    case SelfTestResult::Verdict::Inconclusive: return 2;
    }
    return 1;
}

SelfTestResult runSelfTest(const SelfTestOptions &options)
{
    QElapsedTimer clock;
    clock.start();
    SelfTestResult result;
    const QString gameDir = QDir::cleanPath(QDir(options.gameDirectory).absolutePath());
    auto finish = [&](SelfTestResult::Verdict verdict, QString reason) {
        result.verdict = verdict;
        result.reason = std::move(reason);
        result.totalMs = clock.elapsed();
        return result;
    };

    std::optional<InstallLock> lock;
    if (options.takeLock) {
        auto taken = InstallLock::acquire(gameDir, LockPurpose::SelfTest, QStringLiteral("tavern selftest"));
        if (!taken) {
            result.refused = taken.failure();
            result.firstError = taken.failure().message;
            return finish(SelfTestResult::Verdict::Failed, QStringLiteral("refused: %1").arg(taken.failure().message));
        }
        lock.emplace(std::move(taken).value());
        if (lock->tookOver())
            result.lockNote = QStringLiteral("took over a stale lock left by pid %1 (%2)")
                                  .arg(lock->tookOver()->pid)
                                  .arg(nameOf(lock->tookOver()->purpose));
    }

    // Read as plain JSON: only the one field, so the self-test does not
    // depend on the installer's library.
    if (QFile state(gameDir + QStringLiteral("/.tavern/install.json")); state.open(QIODevice::ReadOnly) && state.size() < 16 * 1024 * 1024)
        result.installVersion = QJsonDocument::fromJson(state.readAll()).object().value(QStringLiteral("version")).toString();
    result.preflight = checkLaunchable(gameDir, LaunchPurpose::SelfTest);
    result.unityVersion = result.preflight.unityVersion;
    if (!result.preflight.launchable()) {
        result.firstError = result.preflight.problems.front().message;
        return finish(SelfTestResult::Verdict::Failed, QStringLiteral("the install is not launchable: %1")
                                                           .arg(nameOf(result.preflight.problems.front().kind)));
    }

    // The work directory: given, or a fresh one that is removed after a pass.
    std::unique_ptr<QTemporaryDir> temporary;
    QString work = options.workDirectory;
    if (work.isEmpty()) {
        temporary = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/tavern-selftest-XXXXXX"));
        if (!temporary->isValid())
            return finish(SelfTestResult::Verdict::Failed, QStringLiteral("cannot create a work directory: %1").arg(temporary->errorString()));
        temporary->setAutoRemove(false);
        work = temporary->path();
    }
    work = QDir::cleanPath(QDir(work).absolutePath());
    result.workDirectory = work;
    const QString cwd = work + QStringLiteral("/cwd");
    if (!QDir().mkpath(cwd))
        return finish(SelfTestResult::Verdict::Failed, QStringLiteral("cannot create %1").arg(cwd));
    QFile::remove(cwd + QStringLiteral("/client.config"));
    if (!QFile::copy(game::clientConfigPath(gameDir), cwd + QStringLiteral("/client.config")))
        return finish(SelfTestResult::Verdict::Failed, QStringLiteral("cannot copy client.config into %1").arg(cwd));
    if (QFile::exists(cwd + QStringLiteral("/token")))
        return finish(SelfTestResult::Verdict::Failed, QStringLiteral("%1 holds a token file; refusing to start").arg(cwd));

    auto user = game::gameUserFrom(QByteArray(sandboxUser), std::nullopt);
    auto profile = game::makeGameProfile(gameDir, work + QStringLiteral("/home"), user.value());
    if (!profile)
        return finish(SelfTestResult::Verdict::Failed, profile.failure().message);

    QProcessEnvironment session;
    session.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    session.insert(QStringLiteral("LANG"), QStringLiteral("en_US.UTF-8"));
    session.insert(QStringLiteral("SDL_VIDEODRIVER"), QStringLiteral("dummy"));
    LaunchSettings settings;
    settings.extraEnvironment = options.extraEnvironment;
    settings.gameArguments = {QStringLiteral("-batchmode"), QStringLiteral("-nographics"), QStringLiteral("-logFile"),
                              work + QStringLiteral("/Player.log")};
    auto spec = buildLaunchSpec(profile.value(), session, settings, work + QStringLiteral("/output.log"));
    if (!spec)
        return finish(SelfTestResult::Verdict::Failed, spec.failure().message);
    spec->workingDirectory = cwd;
    if (auto prepared = prepareLaunch(*spec); !prepared)
        return finish(SelfTestResult::Verdict::Failed, prepared.failure().message);

    const bool logsExisted = QFileInfo(gameDir + QStringLiteral("/Logs")).isDir();
    const QStringList logsBefore = gameLogsIn(gameDir);
    AttemptPlan plan{*spec, options.timeoutSeconds, options.stallSeconds, options.settleMs, options.stopGrace, {}};
    plan.onStarted = [&lock](qint64 pid) {
        // A lock that cannot record the game still locks; only the
        // protection after a killed Tavern is lost, so this is not fatal.
        if (lock)
            static_cast<void>(lock->setGameProcess(pid));
    };

    QString reason;
    SelfTestResult::Verdict verdict = SelfTestResult::Verdict::Failed;
    for (int round = 0; round < 2; ++round) {
        result.attempts.push_back(runAttempt(plan));
        const SelfTestAttempt &attempt = result.attempts.back();
        verdict = judge(attempt, &reason);
        if (!attempt.stalled || round == 1)
            break;
        result.retried = true;
    }
    if (result.retried) {
        reason += result.attempts.back().stalled
                      ? QStringLiteral("; it happened twice, so this run says nothing about the install")
                      : QStringLiteral("; the first attempt stalled before the startup stage (the audio set-up hang) and was retried once");
    }

    // Versions and the first error, from the last attempt's log.
    const QString log = [&] {
        QFile file(spec->playerLog);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.read(8 * 1024 * 1024)) : QString();
    }();
    static const QRegularExpression engine(QStringLiteral("Initialize engine version: (\\S+)"));
    static const QRegularExpression battlenet(QStringLiteral("\\*\\*\\* BattleNet version: (.*)$"),
                                              QRegularExpression::MultilineOption);
    if (const auto match = engine.match(log); match.hasMatch() && match.captured(1) != result.unityVersion)
        result.unityVersion += QStringLiteral(" (the player reports %1)").arg(match.captured(1));
    if (const auto match = battlenet.match(log); match.hasMatch())
        result.gameVersion = match.captured(1).trimmed();
    const SelfTestAttempt &last = result.attempts.back();
    result.firstError = !last.firstError.isEmpty() ? last.firstError : QString();
    if (result.firstError.isEmpty() && verdict != SelfTestResult::Verdict::Passed)
        result.firstError = firstErrorIn(log.isEmpty() ? last.exit.outputTail : log);

    QStringList made;
    for (const QString &name : gameLogsIn(gameDir))
        if (!logsBefore.contains(name))
            made.append(name);
    result.newGameLogs = moveGameLogs(gameDir, made, work + QStringLiteral("/game-logs"), logsExisted);

    result.workKept = options.keepWork || verdict != SelfTestResult::Verdict::Passed || !options.workDirectory.isEmpty();
    if (!result.workKept)
        QDir(work).removeRecursively();
    return finish(verdict, reason);
}

QJsonObject toJson(const LaunchFailure &failure)
{
    return QJsonObject{{QStringLiteral("kind"), nameOf(failure.kind)},
                       {QStringLiteral("message"), failure.message},
                       {QStringLiteral("action"), failure.action}};
}

QJsonObject toJson(const PreflightReport &report)
{
    QJsonArray problems;
    for (const LaunchFailure &problem : report.problems)
        problems.append(toJson(problem));
    return QJsonObject{{QStringLiteral("game_dir"), report.gameDirectory},
                       {QStringLiteral("launchable"), report.launchable()},
                       {QStringLiteral("unity_version"), report.unityVersion},
                       {QStringLiteral("player_version"), report.playerVersion},
                       {QStringLiteral("battle_net_host"), report.battleNetHost},
                       {QStringLiteral("native_imports"), report.nativeImports},
                       {QStringLiteral("stand_ins"), report.standIns},
                       {QStringLiteral("answered_by_default"), QJsonArray::fromStringList(report.answeredByDefault)},
                       {QStringLiteral("without_default"), QJsonArray::fromStringList(report.withoutDefault)},
                       {QStringLiteral("token_present"), report.tokenPresent},
                       {QStringLiteral("problems"), problems}};
}

QJsonObject toJson(const ExitReport &report)
{
    QJsonObject json{{QStringLiteral("outcome"), nameOf(report.outcome)},
                     {QStringLiteral("exit_code"), report.exitCode},
                     {QStringLiteral("signal"), report.signal},
                     {QStringLiteral("runtime_ms"), report.runtimeMs},
                     {QStringLiteral("killed"), report.killed},
                     {QStringLiteral("player_log"), report.playerLog},
                     {QStringLiteral("output_log"), report.outputLog}};
    if (!report.playerLogTail.isEmpty())
        json.insert(QStringLiteral("player_log_tail"), report.playerLogTail);
    if (!report.outputTail.isEmpty())
        json.insert(QStringLiteral("output_tail"), report.outputTail);
    return json;
}

QJsonObject toJson(const SelfTestResult &result)
{
    QJsonArray attempts;
    for (const SelfTestAttempt &attempt : result.attempts) {
        QJsonObject stages;
        for (const StageTime &stage : attempt.stages)
            stages.insert(stage.name, stage.ms >= 0 ? QJsonValue(stage.ms) : QJsonValue());
        QJsonObject json{{QStringLiteral("stages_ms"), stages},
                         {QStringLiteral("stalled"), attempt.stalled},
                         {QStringLiteral("timed_out"), attempt.timedOut},
                         {QStringLiteral("first_error"), attempt.firstError.isEmpty() ? QJsonValue() : QJsonValue(attempt.firstError)},
                         {QStringLiteral("last_line"), attempt.lastLine},
                         {QStringLiteral("stopped_by"), attempt.exit.outcome != ExitReport::Outcome::Stopped
                                                            ? QStringLiteral("nobody (it ended by itself)")
                                                            : attempt.exit.killed ? QStringLiteral("SIGKILL after the grace period")
                                                                                  : QStringLiteral("SIGTERM")},
                         {QStringLiteral("exit"), toJson(attempt.exit)}};
        if (!attempt.startFailure.isEmpty())
            json.insert(QStringLiteral("start_failure"), attempt.startFailure);
        attempts.append(json);
    }
    return QJsonObject{{QStringLiteral("verdict"), nameOf(result.verdict)},
                       {QStringLiteral("passed"), result.verdict == SelfTestResult::Verdict::Passed},
                       {QStringLiteral("reason"), result.reason},
                       {QStringLiteral("unity_version"), result.unityVersion},
                       {QStringLiteral("game_version"), result.gameVersion.isEmpty() ? QJsonValue() : QJsonValue(result.gameVersion)},
                       {QStringLiteral("install_version"), result.installVersion.isEmpty() ? QJsonValue() : QJsonValue(result.installVersion)},
                       {QStringLiteral("first_error"), result.firstError.isEmpty() ? QJsonValue() : QJsonValue(result.firstError)},
                       {QStringLiteral("retried"), result.retried},
                       {QStringLiteral("attempts"), attempts},
                       {QStringLiteral("preflight"), toJson(result.preflight)},
                       {QStringLiteral("work_dir"), result.workDirectory},
                       {QStringLiteral("work_kept"), result.workKept},
                       {QStringLiteral("new_game_logs"), toJsonArray(result.newGameLogs)},
                       {QStringLiteral("refused"), result.refused ? QJsonValue(toJson(*result.refused)) : QJsonValue()},
                       {QStringLiteral("lock_note"), result.lockNote.isEmpty() ? QJsonValue() : QJsonValue(result.lockNote)},
                       {QStringLiteral("total_ms"), result.totalMs}};
}

} // namespace tavern::launch
