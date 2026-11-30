// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Installing the generated stand-ins into a game directory and checking,
// before each start, that they are still there and still cover what the
// game imports. The one stand-in installer: `tavern install` and the repair
// of `tavern verify` (src/install) call installStandIns on the staged tree,
// the launch check (preflight.h) reads its record. Written from our trials
// with a copy of the game under MONO_LOG_LEVEL=debug MONO_LOG_MASK=dll (how
// Mono finds a library, that a dllmap in Mono's config works, what the game
// calls before the login), the project's own rule that no Blizzard file is
// changed (a dllmap block in Mono's config plus the stand-ins in Plugins/),
// stubs/README.md and the output format of stubs/stubgen.py generate
// (manifest.json).
//
// Why this is C++ and not `stubgen.py install`: installing is a copy and a
// text edit, and the check runs before every start. Doing both here means
// starting the game never needs Python. Generating the stand-ins (stubs/
// build: Python and a C compiler) stays a build step that runs when the
// game's import list changes; its output directory is the input here.
//
// What install writes, in this order:
//  1. removes the marker <game>/.tavern-stand-ins.json, so an interrupted
//     install is never mistaken for a complete one;
//  2. removes the libraries the previous marker listed that the new set no
//     longer has;
//  3. copies each built library to Bin/Hearthstone_Data/Plugins/<file>,
//     atomically (a new file renamed into place, so a hard link the staged
//     tree shares with the live one is replaced, never written through),
//     mode 0755 (as the reference install has them); Plugins/ is made when missing (a
//     Tavern install has none from Blizzard; stubgen.py refuses then);
//  4. rewrites Mono's config with the dllmap block in exactly the form
//     stubgen.py writes (so either tool recognises the other's block),
//     keeping every other byte and the file's mode;
//  5. writes the marker: per library its file, size, MD5 and the modules it
//     replaces, the modules deliberately left without one, and the dllmap
//     lines.
// Before any of that it checks that the built set covers the game's
// current imports, and refuses (StandInsOutdated) if it does not.
//
// Mono's config is one of the Unity player's six files (src/unity/
// playerfiles.h) and its MD5 is in the player marker. The block is
// inserted and removed byte-exactly (src/unity/monoconfig.h), so the
// installed config without the block is the package's file; the player
// checks (ensurePlayer and preflight.h) compare that, so the block never
// makes the player count as damaged and never costs a download. After
// writing the block, install refreshes the player marker's entry for the
// config (unity::refreshPlayerMarker), which turns a marker written under
// the earlier rule (config recorded with a block) into one of this rule.

#include <QByteArray>
#include <QByteArrayView>
#include <QSet>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

#include "launchresult.h"
#include "managedimports.h"
#include "monoconfig.h"

namespace tavern::launch {

inline constexpr char standInMarkerName[] = ".tavern-stand-ins.json";
inline constexpr char pluginsDir[] = "Bin/Hearthstone_Data/Plugins";
inline constexpr const char *monoConfigPath = unity::monoConfigTarget;
inline constexpr char managedDir[] = "Bin/Hearthstone_Data/Managed";

struct StandInLibrary {
    QString name;
    // File name inside Plugins/, e.g. "libCoreFoundation.so".
    QString file;
    qint64 size = 0;
    QString md5;
    // The [DllImport] module names this library answers for.
    QStringList modules;
};

struct StandInSet {
    std::vector<StandInLibrary> libraries;
    // Modules the behaviour table leaves without a stand-in on purpose
    // (Linux libraries Mono maps itself, Windows-only names).
    QSet<QString> notStubbed;
    QStringList dllmapLines;
};

// What the built set or the installed set leaves uncovered.
struct Coverage {
    // Imported modules that are neither replaced nor deliberately skipped.
    QStringList unknownModules;
    // "module: function" for each import a replacing library does not export.
    QStringList missingFunctions;

    bool complete() const { return unknownModules.isEmpty() && missingFunctions.isEmpty(); }
    QString describe(int limit = 8) const;
};

// `exports` is parallel to set.libraries.
Coverage coverageOf(const std::vector<AssemblyImports> &imports, const StandInSet &set,
                    const std::vector<QSet<QString>> &exports);

// The stand-in output of stubs/build (manifest.json and lib/), validated.
LaunchResult<StandInSet> readBuiltStandIns(const QString &builtDir);

struct StandInInstallReport {
    StandInSet installed;
    QStringList removed;
    int importCount = 0;
};

LaunchResult<StandInInstallReport> installStandIns(const QString &builtDir, const QString &gameDir);
// The same into the game tree open at `gameFd` (the installer's staged
// tree): every removal, directory and file is made beneath that handle
// (src/engine/dirhandle.h) and what is read in the tree is read through it
// (fs::pinnedPath), so a directory swapped in under the tree's name gets
// nothing. `gameDir` names the tree in messages.
LaunchResult<StandInInstallReport> installStandInsAt(const QString &builtDir, int gameFd, const QString &gameDir);

// The marker; StandInMissing when there is none.
LaunchResult<StandInSet> readStandInMarker(const QString &gameDir);

// Every library the marker lists is in Plugins/ with its size and MD5
// (StandInMissing, StandInChanged), and the game's imports are covered by
// their real exports (StandInsOutdated).
LaunchStatus checkStandIns(const QString &gameDir, const StandInSet &installed,
                           const std::vector<AssemblyImports> &imports);

// Mono's config holds exactly the marker's dllmap lines in one block
// (DllmapMissing otherwise).
LaunchStatus checkDllmap(const QString &gameDir, const StandInSet &installed);

} // namespace tavern::launch
