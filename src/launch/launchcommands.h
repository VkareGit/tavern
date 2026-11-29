#pragma once

// `tavern launch` and `tavern selftest`, as functions the command line
// calls with the arguments after the command name (--json already taken
// out). They keep the command-line contract of src/engine/commandline.h:
// one JSON object on stdout with --json, errors on stderr, status 1 on
// error. Both need a QCoreApplication (they run an event loop).
//
//   tavern launch --game-dir DIR [--home DIR] [--prefix "gamescope -f --"]
//                 [--env NAME=VALUE]... [--keep-graphics] [--check] [--json]
//       Checks the install (preflight.h, for play: the token is required),
//       starts the game as launchspec.h describes and waits for it to end;
//       Ctrl+C or SIGTERM stops it (SIGTERM, then SIGKILL after 10 s).
//       --check only runs the check. Status 0 when the game ran and ended
//       with status 0 or was stopped; 1 otherwise (failed check, failed
//       start, crash). --home defaults to defaultGameHomeRoot().
//
//   tavern selftest --game-dir DIR [--timeout SECONDS] [--work DIR] [--keep]
//                   [--env NAME=VALUE]... [--json]
//       The headless start test (selftest.h). Status 0 passed, 1 failed,
//       2 inconclusive.

#include <QStringList>
#include <QTextStream>

namespace tavern::launch {

int runLaunchCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err);
int runSelftestCommand(const QStringList &arguments, bool json, QTextStream &out, QTextStream &err);

} // namespace tavern::launch
