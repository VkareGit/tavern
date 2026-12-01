// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Is this game directory launchable? Checked before anything is started,
// so the user hears "the stand-ins are outdated" instead of watching the
// game die two seconds in. Written from our trials with a copy of the game
// (the working directory, client.config, the token file, the stand-ins and
// the dllmap Mono reads, the markers of a healthy start) and from the
// game's own files (the Unity version in its globalgamemanagers and the six
// player files that version's Unity package supplies, src/unity).
//
// One check per area, in this order; each reports at most one problem (the
// first it finds in its area), and all areas are checked so the user sees
// everything that is wrong at once:
//
//   game data     Bin/Hearthstone_Data/globalgamemanagers names a Unity
//                 version (GameDataMissing, GameDataCorrupt). When this
//                 fails nothing else is checked: there is no game.
//   Unity player  Tavern's marker names that version (PlayerMissing,
//                 PlayerVersionMismatch) and each of the six files has the
//                 marker's size, mode and MD5 (PlayerChanged); Mono's config
//                 is compared without the stand-in dllmap block.
//   stand-ins     Tavern's stand-in marker exists and each library is there
//                 unchanged (StandInMissing, StandInChanged), and their real
//                 ELF exports, with the record's default answers and the
//                 functions it left without one, cover every module and
//                 function the game's managed DLLs import now
//                 (StandInChanged: the game changed after the install; an
//                 unreadable DLL is GameDataCorrupt).
//   dllmap        Mono's config holds exactly the marker's lines
//                 (DllmapMissing).
//   client.config present (ClientConfigMissing) with a non-empty Aurora.Env
//                 (ClientConfigInvalid).
//   token         <game>/token present (TokenMissing) — only for Play. The
//                 self-test starts the game in a working directory of its
//                 own without a token, so it never needs or reads one.
//
// It reads about 100 MB (the player files, the stand-ins and the managed
// DLLs, the latter mapped and only their tables touched). In Repair mode the
// one thing it may write is Tavern's own link to a saved login, when it is
// missing (game/tokenplace.h ensureTokenReachable, under the token lock).
// Inspect mode writes nothing and takes no lock: it is
// for the checks that promise to change nothing, tavern verify --no-repair
// and tavern launch --check; a missing link is reported in tokenLinkMissing.
//
// The token's reach is a problem for every purpose when something that is
// not Tavern's stands at <game>/token (the self-test and
// the installer's up-to-date decision see it too); a login that is merely
// absent is one only for Play.

#include <QString>
#include <QStringList>

#include <vector>

#include "launchresult.h"

namespace tavern::launch {

enum class LaunchPurpose : quint8 { Play, SelfTest };

enum class PreflightMode : quint8 { Repair, Inspect };

struct PreflightReport {
    QString gameDirectory;
    // The Unity version the game's data names, and the installed player's.
    QString unityVersion;
    QString playerVersion;
    // Aurora.Env of client.config.
    QString battleNetHost;
    int nativeImports = 0;
    int standIns = 0;
    // From the stand-in record: "module: function" of each import answered
    // by Tavern's default, and of each left without an answer (with why).
    QStringList answeredByDefault;
    QStringList withoutDefault;
    // A saved login the game reads: <game>/token is Tavern's link to the
    // token file (put back by the check when it was missing) or a token
    // file of the earlier rule (game/tokenplace.h ensureTokenReachable).
    bool tokenPresent = false;
    // Inspect only: a login is saved, but the link to it is missing (the
    // launch and a repair put it back).
    bool tokenLinkMissing = false;
    std::vector<LaunchFailure> problems;

    bool launchable() const { return problems.empty(); }
};

PreflightReport checkLaunchable(const QString &gameDirectory, LaunchPurpose purpose, PreflightMode mode = PreflightMode::Repair);

} // namespace tavern::launch
