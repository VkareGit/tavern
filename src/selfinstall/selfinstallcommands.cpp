// SPDX-License-Identifier: GPL-3.0-or-later
// The self-install commands (selfinstallcommands.h).
#include "selfinstallcommands.h"

#include "selfinstall.h"

#include <QJsonObject>

namespace tavern::selfinstall {

namespace {

int usage(const CommandContext &context, const QString &message)
{
    return commandFailed(context, message, QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
}

int finish(const CommandContext &context, const Outcome &outcome)
{
    if (!outcome.ok) {
        QJsonObject details = outcome.toJson();
        details.remove(QStringLiteral("error"));
        return commandFailed(context, outcome.error, details);
    }
    return commandSucceeded(context, outcome.toJson(), outcome.toText());
}

int runInstall(const CommandContext &context)
{
    Options options;
    for (const QString &argument : context.arguments) {
        if (argument == QLatin1String("--force"))
            options.force = true;
        else
            return usage(context, QStringLiteral("'self-install' does not take '%1'; run 'tavern help'").arg(argument));
    }
    options.killPoint = crashInjection();
    return finish(context, install(Places::fromEnvironment(), Running::fromProcess(), options));
}

int runUninstall(const CommandContext &context)
{
    Options options;
    bool keep = false;
    for (const QString &argument : context.arguments) {
        if (argument == QLatin1String("--remove-game"))
            options.removeGame = true;
        else if (argument == QLatin1String("--keep-game"))
            keep = true;
        else
            return usage(context, QStringLiteral("'self-uninstall' does not take '%1'; run 'tavern help'").arg(argument));
    }
    if (keep && options.removeGame)
        return usage(context, QStringLiteral("'--keep-game' and '--remove-game' contradict each other; give one"));
    options.killPoint = crashInjection();
    return finish(context, uninstall(Places::fromEnvironment(), Running::fromProcess(), options));
}

int runStatus(const CommandContext &context)
{
    if (!context.arguments.isEmpty())
        return usage(context, QStringLiteral("'self-status' does not take '%1'; run 'tavern help'").arg(context.arguments.first()));
    const Status status = inspect(Places::fromEnvironment(), Running::fromProcess());
    return commandSucceeded(context, status.toJson(), status.toText());
}

constexpr CommandOption installOptions[] = {
    {QLatin1StringView("--force"), {},
     QLatin1StringView("replace an installed Tavern that is newer than this one, or a file at its place Tavern did not write")},
};

constexpr CommandOption uninstallOptions[] = {
    {QLatin1StringView("--keep-game"), {}, QLatin1StringView("keep the game, the login and the settings (the default)")},
    {QLatin1StringView("--remove-game"), {},
     QLatin1StringView("also remove the game from the Tavern folder (your own files in it stay) and Tavern's settings, state and cache")},
};

constexpr CommandOption statusOptions[] = {
    {QLatin1StringView("--json"), {},
     QLatin1StringView("the answer as one JSON object: how this Tavern runs, the installed copy and its entries, and what self-install "
                       "would offer (install, update or none)")},
};

constexpr ExtraCommand commands[] = {
    {QLatin1StringView("self-install"),
     QLatin1StringView("Install this Tavern AppImage on the computer: a copy in ~/.local/lib/tavern, the applications menu entry with "
                       "its icon, the browser login's entry and a 'tavern' command in ~/.local/bin; again to update it"),
     runInstall, installOptions},
    {QLatin1StringView("self-uninstall"),
     QLatin1StringView("Remove the Tavern installed from an AppImage: exactly what self-install wrote and nothing changed since"),
     runUninstall, uninstallOptions},
    {QLatin1StringView("self-status"), QLatin1StringView("Say how this Tavern is installed and what self-install would do"), runStatus,
     statusOptions},
};

} // namespace

std::span<const ExtraCommand> selfInstallCommands()
{
    return commands;
}

} // namespace tavern::selfinstall
