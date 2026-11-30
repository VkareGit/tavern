// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Tavern's command line. Everything the launcher does is a command here, run
// without a display, so scripts and the tests drive exactly the code the
// window will call.
//
// Written from no outside source: the command contract is the project's own
// design: all work is a command of the headless engine with --json, the
// window only calls it, and `tavern --version` works without a display.
//
// The contract every command keeps:
// - `--json` anywhere on the line switches the output to one JSON object on
//   standard output.
// - Success exits with 0. Any error exits with 1 and is reported on standard
//   error, as plain text or, with `--json`, as {"error": "..."}.

#include <QJsonObject>
#include <QLatin1StringView>
#include <QStringList>
#include <QTextStream>

#include <span>

namespace tavern {

// What a command gets to work with: its own arguments (the command name and
// --json already removed), the output mode and the two streams.
struct CommandContext {
    QStringList arguments;
    bool json = false;
    QTextStream &out;
    QTextStream &err;
};

// One option a command takes, for help: "--game-dir", "DIR" (empty for a
// flag), "the game directory".
struct CommandOption {
    QLatin1StringView name;
    QLatin1StringView argument;
    QLatin1StringView description;
};

// A command that lives outside the engine library (the installer, which
// links the download layer the engine does not know). The program that
// links it hands it to runCommandLine, and help lists it with the others,
// with every option it takes.
struct ExtraCommand {
    QLatin1StringView name;
    QLatin1StringView summary;
    int (*run)(const CommandContext &context);
    std::span<const CommandOption> options{};
};

// `tavern version --check`: whether a newer Tavern is out. The engine does
// not reach the network, so the program that links the release check
// (src/releasecheck) hands the work in; it gets the arguments after
// --check. Without it --check is refused.
using VersionCheck = int (*)(const CommandContext &context);

// Runs one command line. `arguments` excludes the program name; output and
// errors go to the given streams so the tests can capture them. `extra`
// adds commands after the engine's own; an extra command cannot replace one
// of them.
int runCommandLine(const QStringList &arguments, QTextStream &out, QTextStream &err,
                   std::span<const ExtraCommand> extra = {}, VersionCheck versionCheck = nullptr);

// The contract above, for extra commands: an error to standard error (text
// or {"error": ...}) with status 1, or the result (JSON object or text) to
// standard output with status 0.
int commandFailed(const CommandContext &context, const QString &message);
// The same with more fields in the JSON error object (e.g. "kind").
int commandFailed(const CommandContext &context, const QString &message, const QJsonObject &details);
int commandSucceeded(const CommandContext &context, const QJsonObject &json, const QString &text);

} // namespace tavern
