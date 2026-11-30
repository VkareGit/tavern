// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// `tavern install` and `tavern verify`, the installer's two commands. They
// live here, not in the engine's command line,
// because they link the download layer, the Unity player installer and the
// game files; src/cli/main.cpp hands them to runCommandLine.
//
// Written from no outside source: the commands, their options and their
// output are the project's own design, in the shape of the
// engine's commands (src/engine/commandline.h); what they do is installer.h
// and gamestatus.h, and Ctrl+C reaches them by Qt's pattern for Unix signals
// (https://doc.qt.io/qt-6/unix-signals.html) with signal-safety(7) for the
// handler, see canceltoken.h.
//
//   tavern install [--game-dir DIR] [--store DIR] [--region eu] [--locale enUS]
//                  [--stand-ins DIR] [--parallel N] [--dry-run] [--json]
//   tavern verify  [--game-dir DIR] [--deep] [--no-repair] [--store DIR]
//                  [--stand-ins DIR] [--json]
//   tavern status  [--game-dir DIR] [--region R] [--locale L] [--offline] [--json]
//
// The program fills in --game-dir and --store from the Tavern folder when
// they are not given, and refuses when no folder is chosen yet
// (src/locations/foldercommands.h), so here they always arrive; called
// without the program's step, a missing --game-dir is still an error.
//       What is installed (from the install state, no network), the token,
//       the lock, and the build the patch service names now (gamestatus.h).
//       Always status 0 when the arguments are right: a failed version check
//       is part of the report ("versionError"), not a failure.
//
// Testing aids, not for everyday use: --only PREFIX (repeatable; install
// only the files whose path in the game directory starts with it),
// --patch-url URL and --cdn-url URL (repeatable; a local server instead of
// Blizzard's), --unity-api URL (Unity's release API; http allowed), and the
// environment variable TAVERN_CRASH_AT=<point>[:<n>], which kills the process
// with SIGKILL at the n-th time (default the first) the install reaches that
// point (installer.h lists them).
//
// Output: text lines as it goes, or with --json one JSON object per line,
// each with an "event" field ("phase", "progress", and last "result").
// Progress (at most one line a second in text, four in --json; the first of
// each phase and the last of a download or a check always) gives files,
// bytes and the download speed. A check of the files reports the
// same way: phase "check" while files are compared by size and time (files
// of filesTotal, no bytes), phase "hash" while they are read and hashed
// (files and bytes, and the reading speed); verify, verify --deep, its
// repair and the hashing steps of an install alike.
//
// Both take the game directory's lock (src/launch/installlock.h; verify only
// when it may repair), so they are refused while the game runs from the
// directory (kind "game-running"), a self-test runs ("selftest-running") or
// another install or repair runs ("install-running"). With --json an error
// is {"error": ..., "kind": ...}: those kinds, "stand-ins-outdated" when the
// built stand-ins do not cover the build, or the engine's error kind.
//
// Exit status: 0 done; 1 failed (or, verify --no-repair, a problem found);
// 130 stopped on request by Ctrl+C (SIGINT) or SIGTERM, for install,
// verify and status alike: every request is cancelled through
// the command's cancel token, the transaction stops cleanly, the game
// directory is as it was and the next run continues where this one
// stopped. The message on standard error says so ("stopped on request
// (Ctrl+C); ..."); with --json it is one object, {"error": ..., "kind":
// "cancelled", "cancelled": true, "signal": "SIGINT" or "SIGTERM"}, and
// every line before it on standard output is a whole JSON object. A stop
// that arrives after the last step changes nothing: the command reports
// what it finished, with status 0. A second signal while the first is
// handled ends the process the default way at once, which the transaction
// survives as it survives SIGKILL (the kill test).

#include <span>

#include "commandline.h"

namespace tavern::install {

std::span<const ExtraCommand> installCommands();

} // namespace tavern::install
