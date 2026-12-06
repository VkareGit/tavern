// SPDX-License-Identifier: GPL-3.0-or-later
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
// The Battle.net login (src/login) reaches the program in two
// parts. The window's part, on Qt WebEngine, is libtavern-login.so beside
// the program; only `tavern open` loads it (src/app/loginlibrary.h), before
// its QGuiApplication, so no other command loads Qt WebEngine. The command
// line's part (`tavern login --callback URI`, the system browser's way back)
// is linked in and needs no web engine and no display.
//
// Where things are is one answer for every command: before a
// command that needs a place runs, src/locations fills in the places it
// was not given from the Tavern folder (foldercommands.h prepareArguments),
// or refuses when no folder is chosen yet; `tavern folder` shows, chooses
// and moves the folder.

#include <QCoreApplication>
#include <QDir>
#include <QTextStream>
#include <QUrl>

#include <cstdio>
#include <memory>
#include <vector>

#include "appimageentry.h"
#include "callbackchannel.h"
#include "commandline.h"
#include "dbusactivation.h"
#include "foldercommands.h"
#include "installcommands.h"
#include "launchcommands.h"
#include "loginlibrary.h"
#include "loginstatus.h"
#include "realbackend.h"
#include "releasewatch.h"
#include "selfinstallcommands.h"
#include "selfupdatecommands.h"
#include "selfinstall.h"
#include "tokenfile.h"
#include "version.h"
#include "weblogin.h"
#include "window.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace {

constexpr tavern::CommandOption openOptions[] = {
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"),
     QLatin1StringView("this Tavern folder for this run (default: the one chosen on the first run, 'tavern folder')")},
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"), QLatin1StringView("the game directory (default: in the Tavern folder)")},
    {QLatin1StringView("--store"), QLatin1StringView("DIR"), QLatin1StringView("the download store (default: in the Tavern folder)")},
    {QLatin1StringView("--home"), QLatin1StringView("DIR"), QLatin1StringView("the game's own home (default: in the Tavern folder)")},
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

// --- logging in and out from the command line ------------------------------------

// The browser's callback, taken out of argv as the first thing main() does
// (callbackchannel.h); the command below hands it to the waiting window.
const tavern::login::CallbackArgument *takenCallback = nullptr;

constexpr tavern::CommandOption loginOptions[] = {
    {QLatin1StringView("--status"), {},
     QLatin1StringView("say whether a login is saved and can be read for you, never showing it; "
                       "exit 0 saved, 3 none, 4 damaged")},
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"), QLatin1StringView("--status: this game directory (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("--status: this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("--status: the settings file that names the Tavern folder")},
    {QLatin1StringView("--callback"), QLatin1StringView("URI"),
     QLatin1StringView("the address the browser hands back at the end of a login started in the window "
                       "(local.tavern.Login.desktop runs this where D-Bus activation is not used)")},
    {QLatin1StringView("--dbus-activated"), {},
     QLatin1StringView("take the browser's address over D-Bus instead (local.tavern.Login.service runs this)")},
    {QLatin1StringView("--remove-appimage-entry"), {},
     QLatin1StringView("stop sending browser logins to a Tavern AppImage: remove the login entry and D-Bus service file "
                       "it wrote in your data folder (files Tavern did not write stay)")},
};

// tavern login --status [--game-dir DIR | --folder DIR | --settings FILE]
// The game directory as `tavern status` finds it.
int runLoginStatus(const tavern::CommandContext &context)
{
    QStringList rest = context.arguments;
    rest.removeAll(QStringLiteral("--status"));
    const tavern::locations::PreparedArguments prepared = tavern::locations::prepareArguments(QStringList{QStringLiteral("status")} + rest);
    if (!prepared.error.isEmpty())
        return tavern::commandFailed(context, prepared.error, QJsonObject{{QStringLiteral("kind"), prepared.kind}});
    QString gameDir;
    for (qsizetype i = 1; i < prepared.arguments.size(); ++i) {
        if (prepared.arguments.at(i) == QLatin1String("--game-dir") && i + 1 < prepared.arguments.size())
            gameDir = prepared.arguments.at(++i);
        else
            return tavern::commandFailed(context, QStringLiteral("'login --status' does not take '%1'; run 'tavern help'").arg(prepared.arguments.at(i)));
    }
    if (gameDir.isEmpty())
        return tavern::commandFailed(context, QStringLiteral("--game-dir needs a value"));
    const tavern::login::LoginStatusResult result = tavern::login::loginStatus(gameDir);
    tavern::commandSucceeded(context, result.json, result.sentence + QLatin1Char('\n'));
    return result.exitCode;
}

int runLogin(const tavern::CommandContext &context)
{
    if (context.arguments.contains(QLatin1String("--status")))
        return runLoginStatus(context);
    if (context.arguments == QStringList{QStringLiteral("--remove-appimage-entry")}) {
        const QString dataHome = tavern::login::userDataHome();
        const tavern::login::EntryChange removed = tavern::login::removeAppImageEntries(dataHome);
        if (!removed.ok)
            return tavern::commandFailed(context, removed.error);
        if (!removed.changed.isEmpty())
            tavern::login::reloadBusServices();
        const QJsonObject json{{QStringLiteral("removed"), QJsonArray::fromStringList(removed.changed)},
                               {QStringLiteral("leftAlone"), removed.foreignPath}};
        QString text = removed.changed.isEmpty() ? QStringLiteral("no login entry of a Tavern AppImage in %1\n").arg(dataHome)
                                                 : QStringLiteral("removed %1\n").arg(removed.changed.join(QStringLiteral(", ")));
        if (!removed.foreignPath.isEmpty())
            text += QStringLiteral("left %1 as it is: Tavern did not write it\n").arg(removed.foreignPath);
        return tavern::commandSucceeded(context, json, text);
    }
    if (context.arguments == QStringList{QStringLiteral("--dbus-activated")}) {
        // The address comes in a D-Bus call, never in argv, so no other
        // user sees it in the process list.
        tavern::login::ActivationOptions options;
        options.socketPath = tavern::login::callbackSocketPath();
        QString message;
        const int status = tavern::login::runActivatedService(options, &message);
        return status == 0 ? 0 : tavern::commandFailed(context, message);
    }
    // The parser sees "--callback" followed by the emptied value, or
    // "--callback=" (the value's bytes are zeros by now).
    bool callback = false;
    for (qsizetype i = 0; i < context.arguments.size(); ++i) {
        const QString &argument = context.arguments.at(i);
        if (argument == QLatin1String("--callback")) {
            callback = true;
            ++i;
        } else if (argument.startsWith(QLatin1String("--callback="))) {
            callback = true;
        } else {
            return tavern::commandFailed(context, QStringLiteral("'login' does not take '%1'; run 'tavern help'").arg(argument));
        }
    }
    if (!callback || !takenCallback || !takenCallback->present())
        return tavern::commandFailed(
            context, QStringLiteral("to log in, open the window (tavern) and press Log in; 'tavern login --status' says whether "
                                    "a login is saved, and 'tavern login --callback URI' only hands the browser's answer to a "
                                    "window that waits for it"));
    const tavern::login::CallbackCommandResult result = tavern::login::runCallbackCommand(*takenCallback);
    if (result.exitCode == 0)
        return tavern::commandSucceeded(context, result.json, result.sentence + QLatin1Char('\n'));
    return tavern::commandFailed(context, result.sentence, result.json);
}

constexpr tavern::CommandOption logoutOptions[] = {
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"),
     QLatin1StringView("the game directory whose saved login is removed (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
};

int runLogout(const tavern::CommandContext &context)
{
    QString gameDir;
    for (qsizetype i = 0; i < context.arguments.size(); ++i) {
        const QString &argument = context.arguments.at(i);
        if (argument == QLatin1String("--game-dir") && i + 1 < context.arguments.size())
            gameDir = context.arguments.at(++i);
        else
            return tavern::commandFailed(context, QStringLiteral("'logout' does not take '%1'; run 'tavern help'").arg(argument));
    }
    if (gameDir.isEmpty())
        return tavern::commandFailed(context, QStringLiteral("--game-dir is required"));
    gameDir = QDir::cleanPath(QDir(gameDir).absolutePath());
    // The key the token was saved with follows from the user name the game
    // sees (src/game/gameprofile.h); a file that does not decrypt with it is
    // not a login Tavern saved, and is left alone.
    const auto user = tavern::game::currentGameUser();
    if (!user)
        return tavern::commandFailed(context, user.failure().message);
    const auto removed = tavern::game::removeTokenFile(gameDir, user.value().name());
    if (!removed.ok()) {
        const QJsonObject refused{{QStringLiteral("gameDir"), gameDir}, {QStringLiteral("removed"), false},
                                  {QStringLiteral("reason"), tavern::game::nameOf(removed.failure().kind)},
                                  {QStringLiteral("tokenPresent"), tavern::game::tokenFilePresent(gameDir)}};
        return tavern::commandFailed(context, removed.failure().message, refused);
    }
    // What really happened: whether this command removed a file.
    const bool was = removed.value();
    const QJsonObject json{{QStringLiteral("gameDir"), gameDir}, {QStringLiteral("removed"), was},
                           {QStringLiteral("tokenPresent"), tavern::game::tokenFilePresent(gameDir)}};
    return tavern::commandSucceeded(context, json,
                                    was ? QStringLiteral("%1: logged out, the saved login is removed\n").arg(gameDir)
                                        : QStringLiteral("%1: no saved login\n").arg(gameDir));
}

constexpr tavern::ExtraCommand loginCommands[] = {
    {QLatin1StringView("login"), QLatin1StringView("Say whether a login is saved (--status), or hand the browser's login to the waiting window"),
     runLogin, loginOptions},
    {QLatin1StringView("logout"), QLatin1StringView("Remove the saved Battle.net login from a game directory"), runLogout,
     logoutOptions},
};

// --- tavern version --check ----------------------------------------------------

// The arguments after --check: [--api-url URL]. Asks whether a newer Tavern
// is out, for any kind of install, since the person asked; nothing is
// written (the window's once-a-day record stays as it is).
int runVersionCheck(const tavern::CommandContext &context)
{
    namespace rc = tavern::releasecheck;
    rc::CheckSettings settings;
    const QStringList &arguments = context.arguments;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        if (arguments.at(i) == QLatin1String("--api-url") && i + 1 < arguments.size() && !arguments.at(i + 1).startsWith(u'-')) {
            settings.apiBase = QUrl(arguments.at(++i), QUrl::StrictMode);
            if (!rc::apiBaseAllowed(settings.apiBase))
                return tavern::commandFailed(context, QStringLiteral("'--api-url' must be an https address, or http to this machine"),
                                             QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
        } else {
            return tavern::commandFailed(context, QStringLiteral("'version --check' does not take '%1'; run 'tavern help'").arg(arguments.at(i)),
                                         QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
        }
    }
    const auto latest = rc::checkNow(settings);
    if (!latest)
        return tavern::commandFailed(context, QStringLiteral("could not check for a newer Tavern: %1").arg(latest.error().message),
                                     QJsonObject{{QStringLiteral("kind"), QStringLiteral("network")}});
    const rc::ReleaseVersion running = rc::runningVersion();
    const bool newer = latest->version && *latest->version > running;
    QJsonObject json{{QStringLiteral("name"), QStringLiteral("tavern")},
                     {QStringLiteral("version"), running.text()},
                     {QStringLiteral("newer"), newer},
                     {QStringLiteral("latest"), latest->version ? QJsonValue(latest->version->text()) : QJsonValue()}};
    if (latest->version)
        json.insert(QStringLiteral("page"), latest->page.toString());
    if (!latest->notOffered.isEmpty())
        json.insert(QStringLiteral("notOffered"), latest->notOffered);
    const QString text = newer ? QStringLiteral("tavern %1\nTavern %2 is out: %3\n").arg(running.text(), latest->version->text(), latest->page.toString())
                               : QStringLiteral("tavern %1 is the newest version\n").arg(running.text());
    tavern::commandSucceeded(context, json, text);
    return newer ? 3 : 0;
}

// --- tavern self-check ---------------------------------------------------------

// What Settings > About's "Check for Tavern updates" does, from a terminal
// (releasewatch.h checkByHandNow): asks now, also when the window's daily
// check is off; a good answer counts as that check's for the day, and
// within a minute of the last check, by hand or daily, its answer is given
// again without asking. Exit 0 this one is the newest, 3 a newer one is
// out, 1 the check failed.
int runSelfCheck(const tavern::CommandContext &context)
{
    namespace rc = tavern::releasecheck;
    rc::HandCheckOptions options;
    const QStringList &arguments = context.arguments;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        if (arguments.at(i) == QLatin1String("--api-url") && i + 1 < arguments.size() && !arguments.at(i + 1).startsWith(u'-')) {
            options.check.apiBase = QUrl(arguments.at(++i), QUrl::StrictMode);
            if (!rc::apiBaseAllowed(options.check.apiBase))
                return tavern::commandFailed(context, QStringLiteral("'--api-url' must be an https address, or http to this machine"),
                                             QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
        } else {
            return tavern::commandFailed(context, QStringLiteral("'self-check' does not take '%1'; run 'tavern help'").arg(arguments.at(i)),
                                         QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
        }
    }
    const rc::HandAnswer answer = rc::checkByHandNow(options);
    const QString running = options.running.text();
    if (answer.kind == rc::HandAnswer::Kind::Failed) {
        const QString message = answer.reused
                                  ? QStringLiteral("could not check for a newer Tavern less than a minute ago; try again later")
                                  : QStringLiteral("could not check for a newer Tavern: %1; try again later").arg(answer.detail);
        return tavern::commandFailed(context, message,
                                     QJsonObject{{QStringLiteral("kind"), QStringLiteral("network")}, {QStringLiteral("asked"), !answer.reused}});
    }
    const bool newer = answer.kind == rc::HandAnswer::Kind::Newer;
    QJsonObject json{{QStringLiteral("name"), QStringLiteral("tavern")},
                     {QStringLiteral("version"), running},
                     {QStringLiteral("newer"), newer},
                     {QStringLiteral("latest"), answer.latest ? QJsonValue(answer.latest->text()) : QJsonValue()},
                     {QStringLiteral("asked"), !answer.reused}};
    if (answer.latest)
        json.insert(QStringLiteral("page"), rc::releasePage(options.check.project, *answer.latest).toString());
    QString text = newer ? QStringLiteral("Tavern %1 is out: %2\n")
                               .arg(answer.latest->text(), rc::releasePage(options.check.project, *answer.latest).toString())
                         : QStringLiteral("tavern %1 is the newest version\n").arg(running);
    if (answer.reused)
        text += QStringLiteral("(the answer of the check less than a minute ago; nothing was asked)\n");
    tavern::commandSucceeded(context, json, text);
    return newer ? 3 : 0;
}

constexpr tavern::CommandOption selfCheckOptions[] = {
    {QLatin1StringView("--api-url"), QLatin1StringView("URL"),
     QLatin1StringView("testing aid: this GitHub API instead of api.github.com (https, or http to this machine)")},
};

constexpr tavern::ExtraCommand selfCheckCommand[] = {
    {QLatin1StringView("self-check"),
     QLatin1StringView("Ask now whether a newer Tavern is out, as Settings > About's \"Check for Tavern updates\" does: the answer "
                       "counts as the window's daily check, and within a minute of the last check it is given again without "
                       "asking; exit 0 this one is the newest, 3 a newer one is out, 1 the check failed"),
     runSelfCheck, selfCheckOptions},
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
        if (name == QLatin1String("--folder"))
            options.folder = absolute(value);
        else if (name == QLatin1String("--game-dir"))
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
    // The login library, and with it Qt WebEngine, only now and before the
    // QGuiApplication. Without it the window still installs and starts the
    // game, and says that logging in is not available.
    QString loginError;
    std::unique_ptr<tavern::app::LoginLibrary> login =
        tavern::app::LoginLibrary::load(tavern::app::LoginLibrary::besideProgram(), &loginError);
    if (login)
        login->prepareProcess();
    else
        std::fprintf(stderr, "tavern: logging in is not available: %s\n", qPrintable(loginError));
    // A Tavern that runs from an AppImage looks for a newer version, and so
    // does a system package, whose window then says to install the new
    // package; a build of the sources does not.
    options->releaseChecks = !tavern::login::runningAppImage().isEmpty()
                          || tavern::selfinstall::fromSystemPackage(tavern::selfinstall::Running::fromProcess().program);
    // How this Tavern is installed, and the offer to install it from its
    // AppImage (src/selfinstall).
    options->selfInstall = true;
    // Updating it to a newer release with the window's button
    // (src/selfupdate).
    options->selfUpdate = true;
    auto shared = std::make_shared<tavern::app::RealBackend::Options>(std::move(*options));
    tavern::app::LoginLibrary *library = login.get();
    return tavern::app::runWindow(
        argc, argv,
        [shared, library]() -> std::unique_ptr<tavern::app::Backend> {
            QCoreApplication::setApplicationVersion(QString::fromLatin1(tavern::version));
            if (library) {
                tavern::login::BridgeOptions bridgeOptions;
                // The first login's callback shape, field names only, as a
                // record of what the login page returns (src/login/callbackshape.h).
                bridgeOptions.shapeRecordPath = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                                              + QStringLiteral("/tavern/login-callback-shape.json");
                shared->login = std::make_unique<tavern::app::WebLogin>(library->bridge(), bridgeOptions);
            }
            auto backend = std::make_unique<tavern::app::RealBackend>(std::move(*shared));
            backend->begin();
            return backend;
        },
        library);
}

} // namespace

int main(int argc, char *argv[])
{
    // First: the browser's callback leaves argv before anything copies it.
    const tavern::login::CallbackArgument callback = tavern::login::CallbackArgument::extract(argc, argv);
    takenCallback = &callback;

    if (wantsWindow(argc, argv))
        return openWindow(argc, argv);

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("tavern"));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(tavern::version));

    QStringList arguments = QCoreApplication::arguments();
    arguments.removeFirst();

    QTextStream out(stdout);
    QTextStream err(stderr);
    // The places the command needs and was not given, from the Tavern
    // folder; or why it cannot run.
    const tavern::locations::PreparedArguments prepared = tavern::locations::prepareArguments(arguments);
    if (!prepared.error.isEmpty()) {
        const tavern::CommandContext context{arguments, arguments.contains(QLatin1String("--json")), out, err};
        return tavern::commandFailed(context, prepared.error, QJsonObject{{QStringLiteral("kind"), prepared.kind}});
    }
    // A move that waits for a disk, or a missing folder: said on every run,
    // on standard error, so the command's own output stays as it is.
    if (!prepared.notice.isEmpty()) {
        if (arguments.contains(QLatin1String("--json")))
            err << QJsonDocument(QJsonObject{{QStringLiteral("notice"), prepared.notice}}).toJson(QJsonDocument::Compact) << '\n';
        else
            err << "tavern: note: " << prepared.notice << '\n';
        err.flush();
    }
    std::vector<tavern::ExtraCommand> commands;
    for (const auto &list : {tavern::install::installCommands(), tavern::launch::launchCommands(),
                             tavern::locations::folderCommands(), std::span<const tavern::ExtraCommand>(loginCommands),
                             tavern::selfinstall::selfInstallCommands(), tavern::selfupdate::selfUpdateCommands(),
                             std::span<const tavern::ExtraCommand>(selfCheckCommand), std::span<const tavern::ExtraCommand>(openCommand)})
        commands.insert(commands.end(), list.begin(), list.end());
    return tavern::runCommandLine(prepared.arguments, out, err, commands, runVersionCheck);
}
