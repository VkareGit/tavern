// tavern: installs, updates and starts Hearthstone on Linux.
//
// One program, two faces. `tavern` with no arguments, or `tavern open
// [options]`, opens the window (src/app) on a QGuiApplication; every other
// command runs on a QCoreApplication and hands its arguments to the
// engine's command line, with the installer's (src/install) and the launch
// area's (src/launch) commands added, so no command but the window needs a
// display or a platform plugin. Which one is decided from argv before any
// Qt application exists.
//
// When the Battle.net login (src/login) is wired in, its process-wide
// setup (login::prepareProcess) goes before the QGuiApplication in
// openWindow, and its provider into RealBackend::Options::login
// (src/app/loginprovider.h).

#include <QCoreApplication>
#include <QDir>
#include <QTextStream>
#include <QUrl>

#include <cstdio>
#include <memory>
#include <vector>

#include "commandline.h"
#include "installcommands.h"
#include "launchcommands.h"
#include "realbackend.h"
#include "version.h"
#include "window.h"

namespace {

constexpr tavern::CommandOption openOptions[] = {
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"),
     QLatin1StringView("the game directory (default $XDG_DATA_HOME/tavern/hearthstone, or the settings file's)")},
    {QLatin1StringView("--store"), QLatin1StringView("DIR"), QLatin1StringView("the download store (default $XDG_CACHE_HOME/tavern/store)")},
    {QLatin1StringView("--home"), QLatin1StringView("DIR"), QLatin1StringView("the game's own home (default $XDG_DATA_HOME/tavern/game-home)")},
    {QLatin1StringView("--stand-ins"), QLatin1StringView("DIR"), QLatin1StringView("the built stand-ins (default: stubs/ next to tavern)")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"),
     QLatin1StringView("the settings file (default $XDG_CONFIG_HOME/tavern/settings.json)")},
    {QLatin1StringView("--patch-url"), QLatin1StringView("URL"),
     QLatin1StringView("testing aid: this patch service instead of Blizzard's (repeatable)")},
    {QLatin1StringView("--cdn-url"), QLatin1StringView("URL"), QLatin1StringView("testing aid: this CDN mirror (repeatable)")},
    {QLatin1StringView("--unity-api"), QLatin1StringView("URL"), QLatin1StringView("testing aid: this Unity release API")},
};

// Reached only when "open" is not the first argument (`tavern --json
// open`): the window is never opened from the middle of a command line.
int openMisplaced(const tavern::CommandContext &context)
{
    return tavern::commandFailed(context, QStringLiteral("'open' opens the window and must come first: tavern open [options]"));
}

constexpr tavern::ExtraCommand openCommand[] = {
    {QLatin1StringView("open"), QLatin1StringView("Open the window (also what 'tavern' alone does)"), openMisplaced, openOptions},
};

bool wantsWindow(int argc, char **argv)
{
    return argc < 2 || QByteArray(argv[1]) == "open";
}

// The options of `tavern open`, read from argv before the application
// exists, so a mistake is reported without a display.
std::optional<tavern::app::RealBackend::Options> openOptionsFrom(int argc, char **argv, QString *error)
{
    tavern::app::RealBackend::Options options;
    const auto absolute = [](const QString &path) { return QDir::cleanPath(QDir(path).absolutePath()); };
    for (int i = 2; i < argc; ++i) {
        const QString name = QString::fromLocal8Bit(argv[i]);
        if (i + 1 >= argc) {
            *error = QStringLiteral("'%1' needs a value; run 'tavern help'").arg(name);
            return std::nullopt;
        }
        const QString value = QString::fromLocal8Bit(argv[++i]);
        if (name == QLatin1String("--game-dir"))
            options.locations.gameDirectory = absolute(value);
        else if (name == QLatin1String("--store"))
            options.locations.store = absolute(value);
        else if (name == QLatin1String("--home"))
            options.locations.gameHome = absolute(value);
        else if (name == QLatin1String("--stand-ins"))
            options.locations.standIns = absolute(value);
        else if (name == QLatin1String("--settings"))
            options.settingsPath = absolute(value);
        else if (name == QLatin1String("--patch-url"))
            options.patchService.append(QUrl(value));
        else if (name == QLatin1String("--cdn-url"))
            options.cdnMirrors.append(QUrl(value));
        else if (name == QLatin1String("--unity-api")) {
            options.unityApi = QUrl(value);
            options.unityAllowHttp = options.unityApi.scheme() == QLatin1String("http");
        } else {
            *error = QStringLiteral("'open' does not take '%1'; run 'tavern help'").arg(name);
            return std::nullopt;
        }
    }
    return options;
}

int openWindow(int argc, char **argv)
{
    QString error;
    auto options = openOptionsFrom(argc, argv, &error);
    if (!options) {
        std::fprintf(stderr, "tavern: %s\n", qPrintable(error));
        return 1;
    }
    // Without any display Qt would abort with a message about plugins; say
    // what is wrong and where the headless commands are instead.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") &&
        qEnvironmentVariableIsEmpty("DISPLAY")) {
        std::fprintf(stderr, "tavern: there is no display to open the window on; 'tavern help' lists the commands, which need none\n");
        return 1;
    }
    auto shared = std::make_shared<tavern::app::RealBackend::Options>(std::move(*options));
    return tavern::app::runWindow(argc, argv, [shared]() -> std::unique_ptr<tavern::app::Backend> {
        QCoreApplication::setApplicationVersion(QString::fromLatin1(tavern::version));
        auto backend = std::make_unique<tavern::app::RealBackend>(std::move(*shared));
        backend->begin();
        return backend;
    });
}

} // namespace

int main(int argc, char *argv[])
{
    if (wantsWindow(argc, argv))
        return openWindow(argc, argv);

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("tavern"));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(tavern::version));

    QStringList arguments = QCoreApplication::arguments();
    arguments.removeFirst();

    QTextStream out(stdout);
    QTextStream err(stderr);
    std::vector<tavern::ExtraCommand> commands;
    for (const auto &list : {tavern::install::installCommands(), tavern::launch::launchCommands(),
                             std::span<const tavern::ExtraCommand>(openCommand)})
        commands.insert(commands.end(), list.begin(), list.end());
    return tavern::runCommandLine(arguments, out, err, commands);
}
