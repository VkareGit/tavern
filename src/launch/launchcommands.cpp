// SPDX-License-Identifier: GPL-3.0-or-later
#include "launchcommands.h"

#include "gameend.h"
#include "gamelogs.h"
#include "gameprocess.h"
#include "installlock.h"
#include "gameprofile.h"
#include "launchspec.h"
#include "loginlog.h"
#include "preflight.h"
#include "selftest.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>

#include <csignal>
#include <optional>

#include <fcntl.h>
#include <unistd.h>

namespace tavern::launch {

namespace {

struct Parsed {
    QHash<QString, QString> values;
    QStringList environment;
    QSet<QString> flags;
};

// `--name value` options from `valued` (each at most once), `--env` (any
// number of times) and bare `flags`. Nothing else is accepted, so a typo is
// an error instead of being ignored.
std::optional<Parsed> parse(const QStringList &arguments, const QStringList &valued, const QStringList &flags, QString *error)
{
    Parsed parsed;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        if (flags.contains(argument)) {
            parsed.flags.insert(argument);
            continue;
        }
        const bool isEnv = argument == QLatin1String("--env");
        if (!isEnv && !valued.contains(argument)) {
            *error = QStringLiteral("unknown argument '%1'").arg(argument);
            return std::nullopt;
        }
        if (i + 1 >= arguments.size()) {
            *error = QStringLiteral("'%1' needs a value").arg(argument);
            return std::nullopt;
        }
        const QString value = arguments.at(++i);
        if (isEnv) {
            parsed.environment.append(value);
        } else if (parsed.values.contains(argument)) {
            *error = QStringLiteral("'%1' is given twice").arg(argument);
            return std::nullopt;
        } else {
            parsed.values.insert(argument, value);
        }
    }
    return parsed;
}

// --graphics low|medium|high, --frame-limit N|game, --vsync on|off: the
// settings for the game's options file (gameoptions.h). Each one given is
// the user's choice and is written; given any, the graphics entry carries
// the default-Low rule unless --keep-graphics or --graphics says otherwise.
std::optional<QList<game::WantedOption>> gameOptionsFrom(const Parsed &parsed, QString *error)
{
    QList<game::WantedOption> options;
    const QString graphics = parsed.values.value(QStringLiteral("--graphics"));
    const QString frames = parsed.values.value(QStringLiteral("--frame-limit"));
    const QString vsync = parsed.values.value(QStringLiteral("--vsync"));
    if (!frames.isEmpty()) {
        bool ok = false;
        const int limit = frames.toInt(&ok);
        if (frames == QLatin1String("game"))
            options.append({game::GameOption::FrameRateLimit, std::nullopt, false});
        else if (ok && limit >= 1 && limit <= 1000)
            options.append({game::GameOption::FrameRateLimit, limit, false});
        else {
            *error = QStringLiteral("--frame-limit takes 1 to 1000 frames per second, or 'game'");
            return std::nullopt;
        }
    }
    if (!vsync.isEmpty()) {
        if (vsync != QLatin1String("on") && vsync != QLatin1String("off")) {
            *error = QStringLiteral("--vsync takes on or off");
            return std::nullopt;
        }
        options.append({game::GameOption::VSync, vsync == QLatin1String("on") ? 1 : 0, false});
    }
    if (!graphics.isEmpty()) {
        const QStringList levels{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")};
        if (!levels.contains(graphics)) {
            *error = QStringLiteral("--graphics takes low, medium or high");
            return std::nullopt;
        }
        if (parsed.flags.contains(QStringLiteral("--keep-graphics"))) {
            *error = QStringLiteral("--graphics and --keep-graphics contradict each other");
            return std::nullopt;
        }
        options.prepend({game::GameOption::GraphicsQuality, int(levels.indexOf(graphics)), false});
    } else if (!options.isEmpty() && !parsed.flags.contains(QStringLiteral("--keep-graphics"))) {
        options.prepend({game::GameOption::GraphicsQuality, 0, true});
    }
    return options;
}

int fail(bool json, QTextStream &err, const QString &message, const QJsonObject &extra = {})
{
    if (json) {
        QJsonObject object = extra;
        object.insert(QStringLiteral("error"), message);
        if (!object.contains(QStringLiteral("kind")))
            object.insert(QStringLiteral("kind"), QStringLiteral("invalid-setting"));
        err << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
    } else {
        err << "tavern: " << message << '\n';
    }
    err.flush();
    return 1;
}

QJsonObject withKind(QJsonObject object, const QString &kind)
{
    object.insert(QStringLiteral("kind"), kind);
    return object;
}

QJsonObject toJson(const AfterGame &after)
{
    QJsonObject json{{QStringLiteral("login"), game::nameOf(after.login)},
                     {QStringLiteral("loginRefused"), after.loginRefused},
                     {QStringLiteral("playerLogCopy"), after.playerLog.copy.isEmpty() ? QJsonValue() : QJsonValue(after.playerLog.copy)}};
    if (after.playerLog.shortened)
        json.insert(QStringLiteral("playerLogShortened"), true);
    if (!after.playerLog.removed.isEmpty())
        json.insert(QStringLiteral("removedCopies"), QJsonArray::fromStringList(after.playerLog.removed));
    if (!after.problems.isEmpty())
        json.insert(QStringLiteral("problems"), QJsonArray::fromStringList(after.problems));
    return json;
}

QString afterGameText(const AfterGame &after)
{
    QString text;
    if (after.loginRefused)
        text += QStringLiteral("Battle.net did not accept the saved login; log in again in the window\n");
    if (!after.playerLog.copy.isEmpty())
        text += QStringLiteral("the game's log is kept as %1%2\n")
                    .arg(after.playerLog.copy, after.playerLog.shortened ? QStringLiteral(" (its end only: it was too long)") : QString());
    for (const QString &problem : after.problems)
        text += QStringLiteral("after the game: %1\n").arg(problem);
    return text;
}

QString describeProblems(const PreflightReport &report)
{
    QString text;
    for (const LaunchFailure &problem : report.problems)
        text += QStringLiteral("  [%1] %2\n      -> %3\n").arg(nameOf(problem.kind), problem.message, problem.action);
    return text;
}

QString preflightText(const PreflightReport &report)
{
    QString text = QStringLiteral("game: %1\n  Unity %2, player %3, %4 native imports, %5 stand-ins, Battle.net host %6, token %7\n")
                       .arg(report.gameDirectory, report.unityVersion, report.playerVersion.isEmpty() ? QStringLiteral("-") : report.playerVersion)
                       .arg(report.nativeImports)
                       .arg(report.standIns)
                       .arg(report.battleNetHost.isEmpty() ? QStringLiteral("-") : report.battleNetHost,
                            report.tokenPresent ? QStringLiteral("present") : QStringLiteral("absent"));
    if (!report.answeredByDefault.isEmpty())
        text += QStringLiteral("  answered by default (the game imports them, the stand-ins lack them): %1\n")
                    .arg(report.answeredByDefault.join(QLatin1String(", ")));
    if (!report.withoutDefault.isEmpty())
        text += QStringLiteral("  without an answer: %1\n").arg(report.withoutDefault.join(QLatin1String(", ")));
    return text;
}

QString absolute(const QString &path)
{
    return QDir::cleanPath(QDir(path).absolutePath());
}

// SIGINT and SIGTERM to Tavern become a request to stop the game, through a
// pipe the event loop watches (a signal handler may only write(2)).
int signalPipe[2] = {-1, -1};

extern "C" void onLaunchStopSignal(int)
{
    const char byte = 1;
    [[maybe_unused]] const ssize_t written = ::write(signalPipe[1], &byte, 1);
}

class StopSignals {
public:
    StopSignals()
    {
        if (::pipe2(signalPipe, O_CLOEXEC | O_NONBLOCK) != 0)
            return;
        struct sigaction action {};
        action.sa_handler = onLaunchStopSignal;
        sigemptyset(&action.sa_mask);
        ::sigaction(SIGINT, &action, &m_oldInt);
        ::sigaction(SIGTERM, &action, &m_oldTerm);
        m_installed = true;
    }
    ~StopSignals()
    {
        if (!m_installed)
            return;
        ::sigaction(SIGINT, &m_oldInt, nullptr);
        ::sigaction(SIGTERM, &m_oldTerm, nullptr);
        ::close(signalPipe[0]);
        ::close(signalPipe[1]);
        signalPipe[0] = signalPipe[1] = -1;
    }
    int readEnd() const { return m_installed ? signalPipe[0] : -1; }

private:
    struct sigaction m_oldInt {};
    struct sigaction m_oldTerm {};
    bool m_installed = false;
};

} // namespace

int runLaunchCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err)
{
    QString error;
    const auto parsed = parse(arguments,
                              {QStringLiteral("--game-dir"), QStringLiteral("--home"), QStringLiteral("--prefix"), QStringLiteral("--graphics"),
                               QStringLiteral("--frame-limit"), QStringLiteral("--vsync")},
                              {QStringLiteral("--keep-graphics"), QStringLiteral("--check")}, &error);
    if (!parsed)
        return fail(json, err, QStringLiteral("launch: %1").arg(error));
    if (!parsed->values.contains(QStringLiteral("--game-dir")))
        return fail(json, err, QStringLiteral("launch: --game-dir DIR is required"));
    const QString gameDir = absolute(parsed->values.value(QStringLiteral("--game-dir")));
    const QString home = absolute(parsed->values.value(QStringLiteral("--home"), defaultGameHomeRoot()));
    const bool checkOnly = parsed->flags.contains(QStringLiteral("--check"));
    QString optionError;
    const auto gameOptions = gameOptionsFrom(*parsed, &optionError);
    if (!gameOptions)
        return fail(json, err, QStringLiteral("launch: %1").arg(optionError));

    // Held until the game ends, so nothing installs, repairs or self-tests
    // this directory under the running game (installlock.h). --check only
    // reads and takes none.
    std::optional<InstallLock> lock;
    if (!checkOnly) {
        auto taken = InstallLock::acquire(gameDir, LockPurpose::Play, QStringLiteral("tavern launch"));
        if (!taken)
            return fail(json, err, QStringLiteral("launch: %1. %2").arg(taken.failure().message, taken.failure().action),
                        QJsonObject{{QStringLiteral("kind"), nameOf(taken.failure().kind)}});
        lock.emplace(std::move(taken).value());
    }

    // --check changes nothing: a missing token link is
    // reported as present (the launch puts it back) but not put back.
    const PreflightReport report = checkLaunchable(gameDir, LaunchPurpose::Play, checkOnly ? PreflightMode::Inspect : PreflightMode::Repair);
    QJsonObject result{{QStringLiteral("preflight"), toJson(report)}};
    if (!report.launchable())
        return fail(json, err, QStringLiteral("launch: the game cannot be started:\n%1").arg(describeProblems(report)).trimmed(),
                    QJsonObject{{QStringLiteral("preflight"), toJson(report)}, {QStringLiteral("kind"), nameOf(report.problems.front().kind)}});
    if (checkOnly) {
        if (json)
            out << QJsonDocument(result).toJson(QJsonDocument::Compact) << '\n';
        else
            out << preflightText(report) << "launchable\n";
        out.flush();
        return 0;
    }

    auto user = game::currentGameUser();
    if (!user)
        return fail(json, err, QStringLiteral("launch: %1").arg(user.failure().message), withKind(result, QStringLiteral("file-error")));
    auto profile = game::makeGameProfile(gameDir, home, user.value());
    if (!profile)
        return fail(json, err, QStringLiteral("launch: %1").arg(profile.failure().message), withKind(result, QStringLiteral("file-error")));
    LaunchSettings settings;
    settings.commandPrefix = parsed->values.value(QStringLiteral("--prefix"));
    settings.extraEnvironment = parsed->environment;
    settings.defaultLowGraphics = !parsed->flags.contains(QStringLiteral("--keep-graphics"));
    settings.gameOptions = *gameOptions;
    auto spec = buildLaunchSpec(profile.value(), QProcessEnvironment::systemEnvironment(), settings);
    if (!spec)
        return fail(json, err, QStringLiteral("launch: [%1] %2").arg(nameOf(spec.failure().kind), spec.failure().message),
                    withKind(result, nameOf(spec.failure().kind)));
    auto prepared = prepareGame(*spec);
    if (!prepared)
        return fail(json, err, QStringLiteral("launch: %1").arg(prepared.failure().message), withKind(result, nameOf(prepared.failure().kind)));
    result.insert(QStringLiteral("launch"), QJsonObject{{QStringLiteral("program"), spec->program},
                                                        {QStringLiteral("arguments"), QJsonArray::fromStringList(spec->arguments)},
                                                        {QStringLiteral("working_dir"), spec->workingDirectory},
                                                        {QStringLiteral("home"), spec->homeRoot},
                                                        {QStringLiteral("user"), user.value().name()},
                                                        {QStringLiteral("output_log"), spec->outputLog},
                                                        {QStringLiteral("player_log"), spec->playerLog},
                                                        {QStringLiteral("graphics_set_to_low"), prepared->graphicsSetToLow},
                                                        {QStringLiteral("options_changed"), QJsonArray::fromStringList(prepared->optionsChanged)}});

    GameProcess process(*spec);
    QEventLoop loop;
    std::optional<ExitReport> exit;
    std::optional<LaunchFailure> startFailure;
    StopSignals stopSignals;
    std::optional<QSocketNotifier> notifier;
    if (stopSignals.readEnd() >= 0) {
        notifier.emplace(stopSignals.readEnd(), QSocketNotifier::Read);
        QObject::connect(&*notifier, &QSocketNotifier::activated, &loop, [&] {
            char buffer[16];
            while (::read(stopSignals.readEnd(), buffer, sizeof buffer) > 0) {
            }
            if (!json)
                out << "stopping the game\n" << Qt::flush;
            process.stop();
        });
    }
    QObject::connect(&process, &GameProcess::started, &loop, [&](qint64 pid) {
        // Not fatal: the lock still holds; only a killed Tavern would then
        // leave the running game unprotected.
        static_cast<void>(lock->setGameProcess(pid));
        result.insert(QStringLiteral("pid"), pid);
        if (!json)
            out << "started the game (pid " << pid << "); its output goes to " << spec->outputLog << '\n' << Qt::flush;
    });
    QObject::connect(&process, &GameProcess::finished, &loop, [&](const ExitReport &report) {
        exit = report;
        loop.quit();
    });
    QObject::connect(&process, &GameProcess::failedToStart, &loop, [&](const LaunchFailure &failure) {
        startFailure = failure;
        loop.quit();
    });
    if (auto started = process.start(); !started)
        return fail(json, err, QStringLiteral("launch: %1").arg(started.failure().message), withKind(result, nameOf(started.failure().kind)));
    loop.exec();
    if (startFailure)
        return fail(json, err, QStringLiteral("launch: %1").arg(startFailure->message), withKind(result, nameOf(startFailure->kind)));

    result.insert(QStringLiteral("exit"), toJson(*exit));
    // After the game: whether Battle.net took the saved login (only the
    // verdict, nothing of the game's login log), and a copy of its log.
    const AfterGame after = afterGame(*spec, *exit, game::defaultLoginRecordPath());
    result.insert(QStringLiteral("afterGame"), toJson(after));
    const bool ok = (exit->outcome == ExitReport::Outcome::Exited && exit->exitCode == 0 && exit->signal == 0) ||
                    exit->outcome == ExitReport::Outcome::Stopped;
    if (json) {
        if (!ok) {
            result.insert(QStringLiteral("error"), QStringLiteral("the game %1 (status %2, signal %3)")
                                                       .arg(nameOf(exit->outcome))
                                                       .arg(exit->exitCode)
                                                       .arg(exit->signal));
            result.insert(QStringLiteral("kind"), exit->outcome == ExitReport::Outcome::FailedStart ? QStringLiteral("failed-start")
                                                                                                    : QStringLiteral("game-failed"));
        }
        (ok ? out : err) << QJsonDocument(result).toJson(QJsonDocument::Compact) << '\n';
    } else {
        QString text = QStringLiteral("the game %1 after %2 s (status %3, signal %4)\n")
                           .arg(nameOf(exit->outcome))
                           .arg(double(exit->runtimeMs) / 1000.0, 0, 'f', 1)
                           .arg(exit->exitCode)
                           .arg(exit->signal);
        if (exit->outcome == ExitReport::Outcome::FailedStart) {
            text += QStringLiteral("the start failed; end of Player.log (%1):\n%2\nend of the output (%3):\n%4\n")
                        .arg(exit->playerLog, exit->playerLogTail.isEmpty() ? QStringLiteral("(not written by this run)") : exit->playerLogTail,
                             exit->outputLog, exit->outputTail);
        }
        text += afterGameText(after);
        (ok ? out : err) << text;
    }
    out.flush();
    err.flush();
    return ok ? 0 : 1;
}

int runSelftestCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err)
{
    QString error;
    const auto parsed = parse(arguments, {QStringLiteral("--game-dir"), QStringLiteral("--timeout"), QStringLiteral("--work")},
                              {QStringLiteral("--keep")}, &error);
    if (!parsed)
        return fail(json, err, QStringLiteral("selftest: %1").arg(error));
    if (!parsed->values.contains(QStringLiteral("--game-dir")))
        return fail(json, err, QStringLiteral("selftest: --game-dir DIR is required"));
    SelfTestOptions options;
    options.gameDirectory = absolute(parsed->values.value(QStringLiteral("--game-dir")));
    if (parsed->values.contains(QStringLiteral("--work")))
        options.workDirectory = absolute(parsed->values.value(QStringLiteral("--work")));
    options.keepWork = parsed->flags.contains(QStringLiteral("--keep"));
    options.extraEnvironment = parsed->environment;
    if (parsed->values.contains(QStringLiteral("--timeout"))) {
        bool ok = false;
        options.timeoutSeconds = parsed->values.value(QStringLiteral("--timeout")).toInt(&ok);
        if (!ok || options.timeoutSeconds < 10 || options.timeoutSeconds > 3600)
            return fail(json, err, QStringLiteral("selftest: --timeout takes 10 to 3600 seconds"));
    }

    const SelfTestResult result = runSelfTest(options);
    if (result.refused)
        return fail(json, err, QStringLiteral("selftest: %1. %2").arg(result.refused->message, result.refused->action),
                    QJsonObject{{QStringLiteral("kind"), nameOf(result.refused->kind)}});
    if (json) {
        out << QJsonDocument(toJson(result)).toJson(QJsonDocument::Compact) << '\n';
    } else {
        QString text = preflightText(result.preflight);
        text += QStringLiteral("selftest: %1 — %2\n").arg(nameOf(result.verdict).toUpper(), result.reason);
        if (!result.gameVersion.isEmpty())
            text += QStringLiteral("  game version: %1%2\n")
                        .arg(result.gameVersion, result.installVersion.isEmpty() ? QString() : QStringLiteral(" (installed build %1)").arg(result.installVersion));
        for (std::size_t i = 0; i < result.attempts.size(); ++i) {
            const SelfTestAttempt &attempt = result.attempts[i];
            QStringList stages;
            for (const StageTime &stage : attempt.stages)
                stages.append(QStringLiteral("%1 %2").arg(stage.name, stage.ms >= 0 ? QStringLiteral("%1 s").arg(double(stage.ms) / 1000.0, 0, 'f', 1)
                                                                                    : QStringLiteral("-")));
            text += QStringLiteral("  attempt %1: %2; %3 after %4 s%5\n")
                        .arg(i + 1)
                        .arg(stages.join(QLatin1String(", ")), nameOf(attempt.exit.outcome))
                        .arg(double(attempt.exit.runtimeMs) / 1000.0, 0, 'f', 1)
                        .arg(attempt.exit.killed ? QStringLiteral(" (needed SIGKILL)") : QString());
        }
        if (!result.firstError.isEmpty())
            text += QStringLiteral("  first error: %1\n").arg(result.firstError);
        text += describeProblems(result.preflight);
        if (!result.lockNote.isEmpty())
            text += QStringLiteral("  %1\n").arg(result.lockNote);
        if (result.workKept)
            text += QStringLiteral("  logs kept in %1 (the game's own logs in %1/game-logs)\n").arg(result.workDirectory);
        out << text;
    }
    out.flush();
    return exitStatusOf(result.verdict);
}

int runNetLogCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err)
{
    QString error;
    const auto parsed = parse(arguments, {QStringLiteral("--home")}, {QStringLiteral("--on"), QStringLiteral("--off")}, &error);
    if (!parsed)
        return fail(json, err, QStringLiteral("net-log: %1").arg(error), QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
    if (!parsed->environment.isEmpty())
        return fail(json, err, QStringLiteral("net-log: unknown argument '--env'"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
    const bool on = parsed->flags.contains(QStringLiteral("--on"));
    const bool off = parsed->flags.contains(QStringLiteral("--off"));
    if (on && off)
        return fail(json, err, QStringLiteral("net-log: --on and --off contradict each other"),
                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
    const QString home = absolute(parsed->values.value(QStringLiteral("--home"), defaultGameHomeRoot()));
    const auto state = on || off ? game::setNetLog(home, on) : game::readNetLog(home);
    if (!state)
        return fail(json, err, QStringLiteral("net-log: %1").arg(state.failure().message),
                    QJsonObject{{QStringLiteral("kind"), game::nameOf(state.failure().kind)}});
    const QJsonObject facts{{QStringLiteral("state"), game::nameOf(state.value())},
                            {QStringLiteral("file"), game::logConfigPath(home)},
                            {QStringLiteral("logs"), game::gameLogsFolder(home)}};
    // Asked to change it, and the game has its own setup: nothing changed.
    if ((on || off) && state.value() == game::NetLog::Foreign)
        return fail(json, err,
                    QStringLiteral("net-log: the game already has its own logging setup in %1; Tavern leaves it as it is")
                        .arg(game::logConfigPath(home)),
                    withKind(facts, QStringLiteral("foreign")));
    if (json) {
        out << QJsonDocument(facts).toJson(QJsonDocument::Compact) << '\n';
    } else {
        switch (state.value()) {
        case game::NetLog::On:
            out << "the detailed network log is on: the game writes more to its GameNetLogger.log from its next start\n";
            break;
        case game::NetLog::Off:
            out << "the detailed network log is off\n";
            break;
        case game::NetLog::Foreign:
            out << "the game has its own logging setup in " << game::logConfigPath(home) << "; Tavern leaves it as it is\n";
            break;
        }
        out << "the logs Tavern keeps of each game: " << game::gameLogsFolder(home) << '\n';
    }
    out.flush();
    return 0;
}

namespace {

int launchCommand(const CommandContext &context)
{
    return runLaunchCommand(context.arguments, context.json, context.out, context.err);
}

int selftestCommand(const CommandContext &context)
{
    return runSelftestCommand(context.arguments, context.json, context.out, context.err);
}

int netLogCommand(const CommandContext &context)
{
    return runNetLogCommand(context.arguments, context.json, context.out, context.err);
}

// --folder and --settings are taken out before the command runs, and the
// places it was not given filled in from the Tavern folder
// (src/locations/foldercommands.h); they are listed for help.
constexpr CommandOption launchOptions[] = {
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"), QLatin1StringView("the game directory (default: the Tavern folder's)")},
    {QLatin1StringView("--home"), QLatin1StringView("DIR"), QLatin1StringView("the game's own home (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
    {QLatin1StringView("--prefix"), QLatin1StringView("\"CMD --\""), QLatin1StringView("run the game through this, e.g. \"gamescope -f --\"")},
    {QLatin1StringView("--env"), QLatin1StringView("NAME=VALUE"), QLatin1StringView("add to the game's environment (repeatable)")},
    {QLatin1StringView("--keep-graphics"), {}, QLatin1StringView("leave the game's graphics settings as they are")},
    {QLatin1StringView("--graphics"), QLatin1StringView("Q"), QLatin1StringView("write this graphics quality: low, medium, high")},
    {QLatin1StringView("--frame-limit"), QLatin1StringView("N"),
     QLatin1StringView("write this frame rate limit, or 'game' to leave it to the game")},
    {QLatin1StringView("--vsync"), QLatin1StringView("on|off"), QLatin1StringView("write vertical sync on or off")},
    {QLatin1StringView("--check"), {}, QLatin1StringView("only check that the install can start; start nothing, take no lock")},
};

constexpr CommandOption selftestOptions[] = {
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"), QLatin1StringView("the game directory (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
    {QLatin1StringView("--timeout"), QLatin1StringView("SECONDS"), QLatin1StringView("10 to 3600 (default 90)")},
    {QLatin1StringView("--work"), QLatin1StringView("DIR"), QLatin1StringView("the work directory (default: a new one in /tmp)")},
    {QLatin1StringView("--keep"), {}, QLatin1StringView("keep the work directory after a pass")},
    {QLatin1StringView("--env"), QLatin1StringView("NAME=VALUE"), QLatin1StringView("add to the game's environment (repeatable)")},
};

constexpr CommandOption netLogOptions[] = {
    {QLatin1StringView("--on"), {}, QLatin1StringView("switch the game's detailed network log on (from the game's next start)")},
    {QLatin1StringView("--off"), {}, QLatin1StringView("switch it off again")},
    {QLatin1StringView("--home"), QLatin1StringView("DIR"), QLatin1StringView("the game's own home (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
};

constexpr ExtraCommand commands[] = {
    {QLatin1StringView("launch"), QLatin1StringView("Check the install and start the game; wait until it ends"), launchCommand,
     launchOptions},
    {QLatin1StringView("selftest"),
     QLatin1StringView("Start the game headless and check it reaches Battle.net (status 0 passed, 1 failed, 2 inconclusive)"),
     selftestCommand, selftestOptions},
    {QLatin1StringView("net-log"),
     QLatin1StringView("Whether the game writes its detailed network log (--on, --off), and where Tavern keeps the logs of each game"),
     netLogCommand, netLogOptions},
};

} // namespace

std::span<const ExtraCommand> launchCommands()
{
    return commands;
}

} // namespace tavern::launch
