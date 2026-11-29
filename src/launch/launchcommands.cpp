#include "launchcommands.h"

#include "gameprocess.h"
#include "gameprofile.h"
#include "launchspec.h"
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

int fail(bool json, QTextStream &err, const QString &message, const QJsonObject &extra = {})
{
    if (json) {
        QJsonObject object = extra;
        object.insert(QStringLiteral("error"), message);
        err << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
    } else {
        err << "tavern: " << message << '\n';
    }
    err.flush();
    return 1;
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
    return QStringLiteral("game: %1\n  Unity %2, player %3, %4 native imports, %5 stand-ins, Battle.net host %6, token %7\n")
        .arg(report.gameDirectory, report.unityVersion, report.playerVersion.isEmpty() ? QStringLiteral("-") : report.playerVersion)
        .arg(report.nativeImports)
        .arg(report.standIns)
        .arg(report.battleNetHost.isEmpty() ? QStringLiteral("-") : report.battleNetHost,
             report.tokenPresent ? QStringLiteral("present") : QStringLiteral("absent"));
}

QString absolute(const QString &path)
{
    return QDir::cleanPath(QDir(path).absolutePath());
}

// SIGINT and SIGTERM to Tavern become a request to stop the game, through a
// pipe the event loop watches (a signal handler may only write(2)).
int signalPipe[2] = {-1, -1};

extern "C" void onStopSignal(int)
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
        action.sa_handler = onStopSignal;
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
    const auto parsed = parse(arguments, {QStringLiteral("--game-dir"), QStringLiteral("--home"), QStringLiteral("--prefix")},
                              {QStringLiteral("--keep-graphics"), QStringLiteral("--check")}, &error);
    if (!parsed)
        return fail(json, err, QStringLiteral("launch: %1").arg(error));
    if (!parsed->values.contains(QStringLiteral("--game-dir")))
        return fail(json, err, QStringLiteral("launch: --game-dir DIR is required"));
    const QString gameDir = absolute(parsed->values.value(QStringLiteral("--game-dir")));
    const QString home = absolute(parsed->values.value(QStringLiteral("--home"), defaultGameHomeRoot()));

    const PreflightReport report = checkLaunchable(gameDir, LaunchPurpose::Play);
    QJsonObject result{{QStringLiteral("preflight"), toJson(report)}};
    if (!report.launchable())
        return fail(json, err, QStringLiteral("launch: the game cannot be started:\n%1").arg(describeProblems(report)).trimmed(), result);
    if (parsed->flags.contains(QStringLiteral("--check"))) {
        if (json)
            out << QJsonDocument(result).toJson(QJsonDocument::Compact) << '\n';
        else
            out << preflightText(report) << "launchable\n";
        out.flush();
        return 0;
    }

    auto user = game::currentGameUser();
    if (!user)
        return fail(json, err, QStringLiteral("launch: %1").arg(user.failure().message), result);
    auto profile = game::makeGameProfile(gameDir, home, user.value());
    if (!profile)
        return fail(json, err, QStringLiteral("launch: %1").arg(profile.failure().message), result);
    LaunchSettings settings;
    settings.commandPrefix = parsed->values.value(QStringLiteral("--prefix"));
    settings.extraEnvironment = parsed->environment;
    settings.defaultLowGraphics = !parsed->flags.contains(QStringLiteral("--keep-graphics"));
    auto spec = buildLaunchSpec(profile.value(), QProcessEnvironment::systemEnvironment(), settings);
    if (!spec)
        return fail(json, err, QStringLiteral("launch: [%1] %2").arg(nameOf(spec.failure().kind), spec.failure().message), result);
    auto prepared = prepareLaunch(*spec);
    if (!prepared)
        return fail(json, err, QStringLiteral("launch: %1").arg(prepared.failure().message), result);
    result.insert(QStringLiteral("launch"), QJsonObject{{QStringLiteral("program"), spec->program},
                                                        {QStringLiteral("arguments"), QJsonArray::fromStringList(spec->arguments)},
                                                        {QStringLiteral("working_dir"), spec->workingDirectory},
                                                        {QStringLiteral("home"), spec->homeRoot},
                                                        {QStringLiteral("user"), user.value().name()},
                                                        {QStringLiteral("output_log"), spec->outputLog},
                                                        {QStringLiteral("player_log"), spec->playerLog},
                                                        {QStringLiteral("graphics_set_to_low"), *prepared}});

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
        return fail(json, err, QStringLiteral("launch: %1").arg(started.failure().message), result);
    loop.exec();
    if (startFailure)
        return fail(json, err, QStringLiteral("launch: %1").arg(startFailure->message), result);

    result.insert(QStringLiteral("exit"), toJson(*exit));
    const bool ok = (exit->outcome == ExitReport::Outcome::Exited && exit->exitCode == 0 && exit->signal == 0) ||
                    exit->outcome == ExitReport::Outcome::Stopped;
    if (json) {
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
        if (result.workKept)
            text += QStringLiteral("  logs kept in %1\n").arg(result.workDirectory);
        out << text;
    }
    out.flush();
    return exitStatusOf(result.verdict);
}

} // namespace tavern::launch
