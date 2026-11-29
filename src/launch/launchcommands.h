// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// `tavern launch` and `tavern selftest`, as functions the command line
// calls with the arguments after the command name (--json already taken
// out). They keep the command-line contract of src/engine/commandline.h:
// one JSON object on stdout with --json, errors on stderr, status 1 on
// error. Both need a QCoreApplication (they run an event loop).
//
// Written from card doc-8 ("Karta: uruchomienie gry": how the game is
// started, F1-F8) and the command contract of commandline.h (decision 3);
// the options are the project's own design for tasks 32 and 33.
//
//   tavern launch --game-dir DIR [--home DIR] [--prefix "gamescope -f --"]
//                 [--env NAME=VALUE]... [--keep-graphics] [--graphics low|medium|high]
//                 [--frame-limit N|game] [--vsync on|off] [--check] [--json]
//       Checks the install (preflight.h, for play: the token is required),
//       starts the game as launchspec.h describes and waits for it to end;
//       Ctrl+C or SIGTERM stops it (SIGTERM, then SIGKILL after 10 s).
//       --graphics, --frame-limit and --vsync are written into the game's
//       options file before the start (src/game/gameoptions.h).
//       --check only runs the check. While the game runs the command holds
//       the game directory's lock (installlock.h, purpose Play), so an
//       install, a repair or a self-test of the same directory is refused;
//       --check takes no lock. Status 0 when the game ran and ended
//       with status 0 or was stopped; 1 otherwise (failed check, failed
//       start, crash). --home defaults to defaultGameHomeRoot().
//
//   tavern selftest --game-dir DIR [--timeout SECONDS] [--work DIR] [--keep]
//                   [--env NAME=VALUE]... [--json]
//       The headless start test (selftest.h), holding the lock (purpose
//       SelfTest). Status 0 passed, 1 failed (or refused: the lock is held,
//       with "kind" in the JSON error), 2 inconclusive.
//
// With --json an error is {"error": ..., "kind": ...}; kind is a
// LaunchError name (launchresult.h), e.g. "game-running", "token-missing".

#include <QStringList>
#include <QTextStream>

#include <span>

#include "commandline.h"

namespace tavern::launch {

int runLaunchCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err);
int runSelftestCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err);

// Both, for runCommandLine (src/cli/main.cpp) and help.
std::span<const ExtraCommand> launchCommands();

} // namespace tavern::launch
