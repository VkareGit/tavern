// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The commands of a Tavern that installs itself from its AppImage
// (selfinstall.h):
//
//   tavern self-install [--force] [--json]
//   tavern self-uninstall [--keep-game | --remove-game] [--json]
//   tavern self-status [--json]
//
// self-install and self-uninstall work only for a Tavern started from an
// AppImage and refuse plainly otherwise; self-status answers everywhere.
// Exit status 0 on success, 1 on a failure or refusal (with "kind" in the
// JSON error: not-appimage, downgrade, foreign-copy, busy, usage, io).
//
// Written from no outside source: the command contract is the project's
// own (src/engine/commandline.h).

#include "commandline.h"

#include <span>

namespace tavern::selfinstall {

std::span<const ExtraCommand> selfInstallCommands();

} // namespace tavern::selfinstall
