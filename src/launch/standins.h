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
// Before any of that it works out what the built set leaves uncovered
// (planDefaults below): a function the game imports that no stand-in
// exports, after a game update added it, gets Tavern's default answer (0,
// NULL, false or 0.0, from the prebuilt library libtavern-defaults.so of
// the set, stubs/runtime/tavern_defaults.c) through a per-function entry in
// the same dllmap block, so the update and the game go on without a new
// Tavern. Install refuses (StandInsOutdated, "a newer Tavern is needed")
// only when the set has no defaults library or too few of its answers.
//
// The per-function entry is mono-config(5)'s
//   <dllmap dll="MODULE" os="!windows"><dllentry dll="tavern-defaults"
//       name="FUNCTION" target="tavern_default_N"/></dllmap>
// Measured on the Mono of the game's Unity player (6000.3.25f1, Hearthstone
// 37.2, MONO_LOG_LEVEL=debug MONO_LOG_MASK=dll): Mono reads the config's
// entries into a list newest first and takes the first whole-library target
// it meets for the module, while a matching function entry wins wherever it
// is. A dllentry's own library counts as such a target, so with the entry
// written after the module's library line every other function of the
// module went to the defaults library too (EntryPointNotFoundException for
// __CFStringMakeConstantString). So the block holds the function entries
// first and the library lines after them, and a module the stand-ins
// answer by name alone (Mono finds Plugins/lib<name>.so without a line)
// gets a line mapping it to its own stand-in after its entries.
//
// What gets no default (recorded, never blocking): a function returning a
// struct by value (its registers or memory the one answer cannot fill
// right) or whose return type the reader cannot tell; Mono raises
// EntryPointNotFoundException if the game ever calls it, as it did before.
// A module nobody classified gets defaults unless Mono could find a real
// library for it (Mono's own config maps it, or its name is a Linux or
// Windows library name); the latter is recorded as left to Mono.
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
// The defaults library: its dllmap target (Plugins/libtavern-defaults.so),
// the name of its exports (tavern_default_0 ...) and how many it has.
inline constexpr char defaultsTarget[] = "tavern-defaults";
inline constexpr char defaultsSymbol[] = "tavern_default_";
inline constexpr int defaultSlots = 256;

// A function the game imports and no stand-in exports, answered by
// Tavern's defaults library.
struct DefaultAnswer {
    QString module;
    QString function;
    // nameOf(ReturnShape): "void", "integer", "float" or "pointer".
    QString returns;
    // The defaults library's export: "tavern_default_N".
    QString answer;

    bool operator==(const DefaultAnswer &) const = default;
};

// A function the game imports and no stand-in exports, left without an
// answer on purpose (a struct returned by value, an unreadable return
// type, a module Mono looks for itself).
struct Unanswered {
    QString module;
    QString function;
    QString reason;

    bool operator==(const Unanswered &) const = default;
};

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
    // The stand-ins, and the defaults library (no modules) when the set has
    // one; a set built before it existed has none.
    std::vector<StandInLibrary> libraries;
    // Modules the behaviour table leaves without a stand-in on purpose
    // (Linux libraries Mono maps itself, Windows-only names).
    QSet<QString> notStubbed;
    // The block's lines: in a built set the library lines of the manifest;
    // in an installed set the whole block, function entries first.
    QStringList dllmapLines;
    // Installed sets only: what the install answered by default and what
    // it left without an answer, sorted by module and function.
    std::vector<DefaultAnswer> defaults;
    std::vector<Unanswered> unanswered;

    // The defaults library's file, empty when the set has none.
    QString defaultsFile() const;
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

// What the stand-ins leave uncovered, and how install deals with it.
struct DefaultPlan {
    std::vector<DefaultAnswer> answered;
    std::vector<Unanswered> unanswered;
    // The per-function dllmap entries (they go before the library lines)
    // and the lines mapping a module answered by name to its own stand-in
    // (they go after).
    QStringList entryLines;
    QStringList selfLines;
    // What cannot be answered because the set has no defaults library, or
    // more functions need one than it has answers; install refuses then.
    QStringList refused;
};

// `exports` is parallel to set.libraries; `monoMapped` names the modules
// the rest of Mono's config maps (stubgen leaves those to Mono). The plan
// is the same for the same input: entries are sorted by module and
// function and numbered in that order.
DefaultPlan planDefaults(const std::vector<AssemblyImports> &imports, const StandInSet &set,
                         const std::vector<QSet<QString>> &exports, const QSet<QString> &monoMapped);

// The modules the dllmap lines of Mono's config outside Tavern's block name.
QSet<QString> monoMappedModules(QByteArrayView config);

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
// (StandInMissing, StandInChanged), and every import of the game is
// exported by a stand-in or recorded as answered by default or left
// without an answer; an import the record does not know means the game
// changed after the install, which a repair (tavern verify) puts right
// (StandInChanged).
LaunchStatus checkStandIns(const QString &gameDir, const StandInSet &installed,
                           const std::vector<AssemblyImports> &imports);

// Mono's config holds exactly the marker's dllmap lines in one block
// (DllmapMissing otherwise).
LaunchStatus checkDllmap(const QString &gameDir, const StandInSet &installed);

} // namespace tavern::launch
