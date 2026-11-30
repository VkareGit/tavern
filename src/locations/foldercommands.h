// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Tavern folder on the command line (task 70). Written from no outside
// source: the command and its options are the project's own design, in the
// shape of the engine's commands (src/engine/commandline.h); what they do is
// foldercheck.h, foldermove.h and resolver.h.
//
//
//   tavern folder [--settings FILE] [--json]
//       Where everything is: the folder (or the separate places of an older
//       settings file), the game directory, the game's home and the store;
//       when nothing is chosen yet, what an earlier install left in the old
//       places. Status 0 either way.
//   tavern folder --set DIR [--allow-little-room] [--settings FILE] [--json]
//       Chooses DIR as the Tavern folder, after the checks of foldercheck.h
//       (status 1 with a "kind" for each refusal). When the game fits but
//       its download does not quite, the choice is refused unless
//       --allow-little-room says to go ahead. DIR may be the folder of an
//       earlier install, which is then kept where it is.
//   tavern folder --set DIR --replace [...]
//       While the chosen folder is missing (not there, or another folder in
//       its place), --set takes back only the folder whose marker carries
//       the settings' id ("not-the-missing-folder" otherwise); --replace
//       starts over with DIR instead, as a first choice would.
//   tavern folder --move DIR [--settings FILE] [--json]
//       Moves the Tavern folder to DIR without downloading anything
//       (foldermove.h), printing progress; Ctrl+C stops it before the switch
//       and leaves everything where it was (status 130). Refused
//       ("unfinished-move") while an earlier move waits for a disk. Entries
//       of the folder that are not Tavern's stay where they are: one
//       sentence says which before the first step ("event": "kept" with
//       "kept" and "message" in --json) and the result again ("kept").
//
//   A refusal of --set or --move whose new subfolder would do
//   (foldercheck.h) ends with that folder and the exact command that uses
//   it, and carries it as "suggestion" in --json.
//   tavern folder --forget-move [--settings FILE] [--json]
//       Drops the record of a move that waits for a disk (after one more
//       try to finish it), and says what stays where ("leftBehind").
//
// And for every other command that needs a place: prepareArguments takes
// --folder DIR and --settings FILE out of the arguments of install, verify,
// status, launch, selftest, logout and store, and adds the --game-dir,
// --home or --store the command needs and was not given, from the resolver
// (resolver.h). When nothing is chosen, it refuses with a sentence that says
// how to choose, instead of falling back to a default. What waits (a move,
// a missing folder) is handed back as a notice the program prints.
//
// Testing aid: TAVERN_CRASH_AT=<point>[:<n>] kills the process with SIGKILL
// at the n-th visit of a kill point of foldermove.h.

#include "commandline.h"

#include <QStringList>

#include <span>

namespace tavern::locations {

std::span<const ExtraCommand> folderCommands();

struct PreparedArguments {
    QStringList arguments;
    // Not empty: the command must not run; this is why, and the kind for
    // --json ("no-folder", "settings", "moving").
    QString error;
    QString kind;
    // What the person must know although the command runs: a move that
    // waits for a disk, a missing folder (resolver.h "problem").
    QString notice;
};

PreparedArguments prepareArguments(const QStringList &arguments);

} // namespace tavern::locations
