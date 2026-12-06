// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where a game directory stands, for `tavern status` and the window's start
// and Play: what is installed (from the install state alone, no
// network), whether the login token is there, whether something holds the
// game directory's lock, and, unless offline, which build Blizzard's patch
// service names for the region now. Written from installstate.h (the state
// file), the versions table (https://wowdev.wiki/TACT#HTTP_URLs: one row per
// region, its build config is the build) and src/launch/installlock.h.
//
// The version check asks for one small table (a few hundred bytes) and
// nothing else, so it is quick; with no network it fails as a value and the
// local part of the report is still there, which is how an installed game
// stays playable offline.
//
// An update is due when the patch service's build config differs from the
// installed one, or when the region or language asked for differs from the
// installed one (the next install changes the files then).
//
// Blocks while it asks the network (spins a local event loop), so it needs
// a QCoreApplication and runs in the calling thread, like installGame. How
// long a dead network can hold it is network.settings' connect timeout and
// retries; the window uses short ones before Play.

#include <QString>
#include <QtGlobal>

#include <optional>

#include "installlock.h"
#include "installstate.h"
#include "loginlog.h"
#include "networksource.h"
#include "result.h"
#include "versionservice.h"

namespace tavern::install {

struct StatusSettings {
    QString gameDir;
    // The region and language the user wants; empty: the installed ones.
    QString region;
    QString locale;
    // Patch service hosts and download settings; region comes from above.
    NetworkSourceOptions network;
    // Only the local part: no request is made.
    bool offline = false;
    // Tavern's record of whether the game took the saved login
    // (src/game/loginlog.h); empty: not looked at.
    QString loginRecord;
};

struct GameStatusReport {
    QString gameDir;
    // A directory is there at the path.
    bool directoryExists = false;
    // The install state, when the directory has a readable one.
    std::optional<InstallState> state;
    // Why the state could not be read (it is there but broken).
    QString stateError;
    // An interrupted install of some build waits in the side directory.
    bool interruptedInstall = false;
    bool tokenPresent = false;
    // The game refused the login saved now when it last started
    // (game::savedLoginRefused), and what the record says of the last game
    // that told (nullopt: no record, or none was asked for).
    bool loginRefused = false;
    std::optional<game::LoginRecord> lastGameLogin;
    std::optional<launch::LockHolder> lock;

    // The region and language the check was for.
    QString region;
    QString locale;
    // The build the patch service names now; nullopt when offline or when
    // the check failed (versionError says why).
    std::optional<VersionRecord> available;
    std::optional<Error> versionError;
    // Whether the version check went only to https hosts (networksource.h):
    // false when a plain-http patch service was given, so the
    // build it names is not proven to be Blizzard's.
    bool patchServiceAuthenticated = false;

    bool installed() const { return state.has_value(); }
    // Known to be due: the check succeeded and names another build, or the
    // region or language asked for is not the installed one.
    bool updateAvailable() const;
};

GameStatusReport checkGameStatus(const StatusSettings &settings);

} // namespace tavern::install
