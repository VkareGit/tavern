// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// `tavern self-update [--json]`: the window's "Update Tavern" from a
// terminal (updater.h does the work).
//
// Exit status: 0 updated, or already the newest; 3 a newer Tavern is out
// that this one cannot put in place itself (a system package, a build of
// the sources: the output says what to do); 1 a failure or a refusal, with
// "kind" in the JSON error (busy, network, release, address, too-large,
// no-space, checksum, not-appimage, io, install, usage); 130 stopped by
// Ctrl+C or SIGTERM, with nothing changed. With --json it prints one object
// per line as it goes ("phase" and "progress" events, as `install` does)
// and the result last.
//
// Written from no outside source: the command contract is the project's
// own (src/engine/commandline.h, docs/commands.md).

#include "commandline.h"

#include <span>

namespace tavern::selfupdate {

std::span<const ExtraCommand> selfUpdateCommands();

} // namespace tavern::selfupdate
