// SPDX-License-Identifier: GPL-3.0-or-later
// tavern-launch-tool: drives the launch area exactly as the command line
// will, until src/cli wires it in, plus the steps the evidence needs that
// belong to other tasks' commands (the install). Used by tests/launch/run.
//
//   tavern-launch-tool launch ...      = tavern launch ...   (launchcommands.h)
//   tavern-launch-tool selftest ...    = tavern selftest ... (launchcommands.h)
//   tavern-launch-tool check --game-dir DIR [--self-test]
//       the preflight report as JSON; status 0 if launchable
//   tavern-launch-tool setup --game-dir DIR --stand-ins BUILT --cache DIR [--region eu --locale enUS]
//       what an install does before the first start, through Tavern's own
//       modules: unity::ensurePlayer, installStandIns, game::writeClientConfig
//   tavern-launch-tool install-stand-ins --game-dir DIR --stand-ins BUILT
//   tavern-launch-tool write-test-token --game-dir DIR --user NAME --token TEXT
//       a made-up token for a made-up user, through src/game (the callback
//       parser and writeTokenFile); refuses a token that does not start
//       with "EU-TAVERN-FICTIONAL", so a real one cannot go in by mistake
//   tavern-launch-tool probe --game-dir DIR --work DIR [--user NAME] [--cwd DIR]
//                     [--no-dummy-video] [--until TEXT] [--timeout S] [--env N=V]...
//       one headless start through buildLaunchSpec and GameProcess (the
//       launch path, not the self-test's), stopped when TEXT appears in the
//       log or at the timeout; prints the ExitReport as JSON
//
// All game starts are -batchmode -nographics with a throwaway HOME under
// --work and a timeout, as the project rules require.

#include "ensureplayer.h"
#include "gameprocess.h"
#include "gameprofile.h"
#include "launchcommands.h"
#include "launchspec.h"
#include "logincallback.h"
#include "preflight.h"
#include "selftest.h"
#include "standins.h"
#include "clientconfig.h"
#include "tokenfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include <optional>

using namespace tavern;
using namespace tavern::launch;

namespace {

QTextStream out(stdout);
QTextStream err(stderr);

int print(const QJsonObject &object, int status = 0)
{
    out << QJsonDocument(object).toJson(QJsonDocument::Indented);
    out.flush();
    return status;
}

int die(const QString &message)
{
    err << "tavern-launch-tool: " << message << '\n';
    err.flush();
    return 1;
}

// --name value pairs, --env repeated, and bare flags.
struct Options {
    QHash<QString, QString> values;
    QStringList environment;
    QSet<QString> flags;
    QString value(const char *name) const { return values.value(QLatin1String(name)); }
    bool has(const char *name) const { return values.contains(QLatin1String(name)) || flags.contains(QLatin1String(name)); }
};

Options options(const QStringList &arguments, const QStringList &flags)
{
    Options parsed;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &name = arguments.at(i);
        if (flags.contains(name))
            parsed.flags.insert(name);
        else if (name == QLatin1String("--env") && i + 1 < arguments.size())
            parsed.environment.append(arguments.at(++i));
        else if (i + 1 < arguments.size())
            parsed.values.insert(name, arguments.at(++i));
        else
            parsed.flags.insert(name);
    }
    return parsed;
}

QString absolute(const QString &path)
{
    return QDir::cleanPath(QDir(path).absolutePath());
}

int runCheck(const Options &o)
{
    const auto report = checkLaunchable(absolute(o.value("--game-dir")), o.has("--self-test") ? LaunchPurpose::SelfTest : LaunchPurpose::Play);
    return print(toJson(report), report.launchable() ? 0 : 1);
}

int runInstallStandIns(const Options &o)
{
    auto report = installStandIns(absolute(o.value("--stand-ins")), absolute(o.value("--game-dir")));
    if (!report)
        return print(QJsonObject{{QStringLiteral("error"), toJson(report.failure())}}, 1);
    QJsonArray libraries;
    for (const StandInLibrary &library : report->installed.libraries)
        libraries.append(QJsonObject{{QStringLiteral("file"), library.file}, {QStringLiteral("md5"), library.md5},
                                     {QStringLiteral("modules"), QJsonArray::fromStringList(library.modules)}});
    return print(QJsonObject{{QStringLiteral("stand_ins"), libraries},
                             {QStringLiteral("dllmap_lines"), report->installed.dllmapLines.size()},
                             {QStringLiteral("removed"), QJsonArray::fromStringList(report->removed)},
                             {QStringLiteral("native_imports_covered"), report->importCount}});
}

int runSetup(const Options &o)
{
    const QString gameDir = absolute(o.value("--game-dir"));
    QJsonObject result;

    unity::EnsureOptions ensure;
    ensure.log = [](const QString &line) { err << "unity: " << line << '\n' << Qt::flush; };
    const unity::EnsureOutcome player = unity::ensurePlayer(gameDir, absolute(o.value("--cache")), ensure);
    if (!player.ok())
        return die(QStringLiteral("ensurePlayer: %1").arg(player.error.message));
    result.insert(QStringLiteral("unity_player"), QJsonObject{{QStringLiteral("action"), unity::nameOf(player.report->action)},
                                                              {QStringLiteral("version"), player.report->version},
                                                              {QStringLiteral("bytes_downloaded"), player.report->bytesDownloaded}});

    auto standIns = installStandIns(absolute(o.value("--stand-ins")), gameDir);
    if (!standIns)
        return print(QJsonObject{{QStringLiteral("error"), toJson(standIns.failure())}}, 1);
    result.insert(QStringLiteral("stand_ins"), int(standIns->installed.libraries.size()));
    result.insert(QStringLiteral("dllmap_lines"), standIns->installed.dllmapLines.size());
    result.insert(QStringLiteral("native_imports_covered"), standIns->importCount);

    const auto region = game::regionFromName(o.values.value(QStringLiteral("--region"), QStringLiteral("eu")));
    if (!region)
        return die(QStringLiteral("unknown region"));
    const QString locale = o.values.value(QStringLiteral("--locale"), QStringLiteral("enUS"));
    if (auto written = game::writeClientConfig(gameDir, *region, locale); !written)
        return die(written.failure().message);
    result.insert(QStringLiteral("client_config"), game::clientConfigPath(gameDir));
    return print(result);
}

int runWriteTestToken(const Options &o)
{
    const QString token = o.value("--token");
    if (!token.startsWith(QLatin1String("EU-TAVERN-FICTIONAL")))
        return die(QStringLiteral("only made-up tokens starting with EU-TAVERN-FICTIONAL are written here"));
    auto user = game::gameUserFrom(o.value("--user").toUtf8(), std::nullopt);
    if (!user)
        return die(user.failure().message);
    auto profile = game::makeGameProfile(absolute(o.value("--game-dir")), absolute(o.value("--game-dir")) + QStringLiteral("/unused-home"),
                                         user.value());
    if (!profile)
        return die(profile.failure().message);
    // The same route a real login takes: the callback address, then the file.
    const QByteArray callback = "blizzard-hearthstone://localhost:0/?ST=" + QUrl::toPercentEncoding(token) + "&accountId=1";
    auto parsed = game::tokenFromCallback(callback);
    if (!parsed)
        return die(parsed.failure().message);
    if (auto written = game::writeTokenFile(profile.value(), parsed.value()); !written)
        return die(written.failure().message);
    return print(QJsonObject{{QStringLiteral("token_file"), game::tokenFilePath(profile.value().gameDirectory)},
                             {QStringLiteral("encrypted_for_user"), user.value().name()},
                             {QStringLiteral("bytes"), QFileInfo(game::tokenFilePath(profile.value().gameDirectory)).size()}});
}

int runProbe(const Options &o)
{
    const QString gameDir = absolute(o.value("--game-dir"));
    const QString work = absolute(o.value("--work"));
    const QString userName = o.values.value(QStringLiteral("--user"), QStringLiteral("tavern-sandbox"));
    const int timeout = o.values.value(QStringLiteral("--timeout"), QStringLiteral("60")).toInt();
    const QString until = o.value("--until");
    if (!QDir().mkpath(work))
        return die(QStringLiteral("cannot create %1").arg(work));

    auto user = game::gameUserFrom(userName.toUtf8(), std::nullopt);
    auto profile = game::makeGameProfile(gameDir, work + QStringLiteral("/home"), user.value());
    if (!profile)
        return die(profile.failure().message);
    QProcessEnvironment session;
    session.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    session.insert(QStringLiteral("LANG"), QStringLiteral("en_US.UTF-8"));
    if (!o.has("--no-dummy-video"))
        session.insert(QStringLiteral("SDL_VIDEODRIVER"), QStringLiteral("dummy"));
    LaunchSettings settings;
    settings.extraEnvironment = o.environment;
    settings.commandPrefix = o.value("--prefix");
    settings.gameArguments = {QStringLiteral("-batchmode"), QStringLiteral("-nographics"), QStringLiteral("-logFile"),
                              work + QStringLiteral("/Player.log")};
    auto spec = buildLaunchSpec(profile.value(), session, settings, work + QStringLiteral("/output.log"));
    if (!spec)
        return print(QJsonObject{{QStringLiteral("error"), toJson(spec.failure())}}, 1);
    if (o.has("--cwd"))
        spec->workingDirectory = absolute(o.value("--cwd"));
    auto prepared = prepareLaunch(*spec);
    if (!prepared)
        return die(prepared.failure().message);
    QFile::remove(spec->playerLog);

    GameProcess process(*spec);
    QEventLoop loop;
    std::optional<ExitReport> exit;
    qint64 untilMs = -1;
    qint64 startCallMs = -1;
    QElapsedTimer clock;
    QTimer poll;
    poll.setInterval(100);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (untilMs < 0 && !until.isEmpty()) {
            QFile log(spec->playerLog);
            if (log.open(QIODevice::ReadOnly) && QString::fromUtf8(log.readAll()).contains(until)) {
                untilMs = process.elapsedMs();
                // A few seconds more for what follows the line.
                QTimer::singleShot(4000, &loop, [&] { process.stop(std::chrono::seconds(10)); });
            }
        }
        if (process.elapsedMs() > qint64(timeout) * 1000)
            process.stop(std::chrono::seconds(10));
    });
    QObject::connect(&process, &GameProcess::started, &loop, [&](qint64) { poll.start(); });
    QObject::connect(&process, &GameProcess::finished, &loop, [&](const ExitReport &report) {
        exit = report;
        loop.quit();
    });
    QObject::connect(&process, &GameProcess::failedToStart, &loop, [&](const LaunchFailure &) { loop.quit(); });
    clock.start();
    if (auto started = process.start(); !started)
        return die(started.failure().message);
    startCallMs = clock.elapsed();
    loop.exec();
    if (!exit)
        return die(QStringLiteral("the game did not start"));
    return print(QJsonObject{{QStringLiteral("start_returned_after_ms"), startCallMs},
                             {QStringLiteral("until"), until},
                             {QStringLiteral("until_seen_ms"), untilMs},
                             {QStringLiteral("program"), spec->program},
                             {QStringLiteral("arguments"), QJsonArray::fromStringList(spec->arguments)},
                             {QStringLiteral("working_dir"), spec->workingDirectory},
                             {QStringLiteral("HOME"), spec->environment.value(QStringLiteral("HOME"))},
                             {QStringLiteral("USER"), spec->environment.value(QStringLiteral("USER"))},
                             {QStringLiteral("exit"), toJson(*exit)}});
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QStringList arguments = QCoreApplication::arguments().mid(1);
    if (arguments.isEmpty())
        return die(QStringLiteral("usage: tavern-launch-tool launch|selftest|check|setup|install-stand-ins|write-test-token|probe ..."));
    const QString command = arguments.takeFirst();
    const bool json = arguments.removeAll(QStringLiteral("--json")) > 0;
    if (command == QLatin1String("launch"))
        return runLaunchCommand(arguments, json, out, err);
    if (command == QLatin1String("selftest"))
        return runSelftestCommand(arguments, json, out, err);
    const Options o = options(arguments, {QStringLiteral("--self-test"), QStringLiteral("--no-dummy-video")});
    if (command == QLatin1String("check"))
        return runCheck(o);
    if (command == QLatin1String("setup"))
        return runSetup(o);
    if (command == QLatin1String("install-stand-ins"))
        return runInstallStandIns(o);
    if (command == QLatin1String("write-test-token"))
        return runWriteTestToken(o);
    if (command == QLatin1String("probe"))
        return runProbe(o);
    return die(QStringLiteral("unknown command %1").arg(command));
}
