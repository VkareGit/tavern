// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where each file of the install manifest goes in the game directory, and
// which manifest entries a Linux install leaves out. Written from our own
// comparison of the install manifest with a working Linux install of the
// game, checked against reference-manifest.tsv (that reference install's
// file list, written by bin/reference-manifest beside the recordings, not
// part of the repository) and tools/compare_install.py, an independent
// implementation of the same rules. This is the one place the rules live:
// `tavern plan` and the installer both call installTarget.
//
// The rules, applied in this order to the whole relative path, with `s` a
// non-empty rest of the path (subdirectories included):
//
//   Hearthstone.app/Contents/Resources/Data/s           -> Bin/Hearthstone_Data/s
//   Hearthstone.app/Contents/Resources/PlayerIcon.icns  -> Bin/Hearthstone_Data/Resources/PlayerIcon.icns
//   any other path under Hearthstone.app/               -> left out (the macOS app shell)
//   any path under Hearthstone Beta Launcher.app/       -> left out (the macOS launcher)
//   anything else                                       -> the same path
//
// Names are case-sensitive and use '/'. Nothing else is rewritten: a ".app"
// further down a path and Data/OSX/ stay as they are.
//
// The tags that select the files: the macOS build of the game ("OSX") on the
// live channel ("Production") in the asked locale. The service region does
// not add a tag: the manifest's "EU" tag as a fourth condition selects 5 485
// entries instead of 5 524, fewer than the reference install has.

#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include "result.h"

namespace tavern {

inline constexpr char installPlatformTag[] = "OSX";
inline constexpr char installChannelTag[] = "Production";

// The tags an install in `locale` selects with, in the order the plan
// reports them.
QStringList installTags(QStringView locale);

enum class InstallRule : quint8 {
    // Hearthstone.app/Contents/Resources/Data/s -> Bin/Hearthstone_Data/s
    GameData,
    // The player icon, moved next to the game data.
    PlayerIcon,
    // Kept under its own path.
    SamePath,
    // Left out: the rest of the macOS app shell.
    DropAppShell,
    // Left out: the separate macOS launcher.
    DropBetaLauncher,
};

// A stable name for a rule, for the plan's JSON and its text output.
QLatin1StringView installRuleName(InstallRule rule);

struct InstallTarget {
    InstallRule rule = InstallRule::SamePath;
    // The path relative to the game directory; empty when the entry is
    // left out.
    QString path;

    bool dropped() const { return path.isEmpty(); }
};

// The target of the manifest path `source`. Malformed when `source` is not
// a safe relative path (see isSafeRelativePath), because it is going to
// name a file on disk.
Result<InstallTarget> installTarget(QStringView source);

// A relative path that stays inside the directory it is joined to: not
// empty, no leading '/', no empty, "." or ".." segment, no control
// characters.
bool isSafeRelativePath(QStringView path);

} // namespace tavern
