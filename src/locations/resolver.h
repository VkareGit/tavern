// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The one answer to "where is everything", for the window and
// every command without one. Written from no outside source: the order below
// is the project's own design; the old defaults it still honours are the XDG
// base directory specification's
// (https://specifications.freedesktop.org/basedir-spec/latest/, places.h). In this order, the first that applies wins,
// place by place:
//
//   1. an explicit option: --game-dir, --home, --store (and --settings for
//      the settings file); the tests and test installs rely on these;
//   2. --folder DIR: that Tavern folder, for this one run (not saved);
//   3. the settings file's "tavernFolder";
//   4. the settings file's "locations" (the shape before the Tavern folder): when it
//      names a game directory "hearthstone" whose home and store are, or
//      by the old defaults would have been, the folder's own (the store may
//      still be the old one in $XDG_CACHE_HOME), its parent is taken as the
//      Tavern folder (other entries in it are left where they are and
//      named, but only when the folder shows it is Tavern's: an installed
//      game, the store or a saved login); otherwise the three places are
//      kept as they are, as
//      "custom locations", each one the file does not name taking the old
//      XDG default;
//   5. nothing: the folder is not chosen yet. The window then asks
//      (first run) and a command that needs a place refuses and says how
//      to choose; it never falls back to a default on its own.
//
// Before answering, an interrupted move (foldermove.h) or store adoption
// recorded in the settings file is finished or undone, so whatever a kill
// left is put right by the next start of any Tavern; one that waits for a
// disk is described in Layout::pendingMove and "problem". A folder named by
// the settings that is not there (or not the chosen one) is told in
// Layout::missing and "problem".

#include "places.h"
#include "savedlocations.h"

#include <QString>

#include <optional>

namespace tavern::locations {

struct Overrides {
    QString settingsPath;
    QString folder;
    QString gameDirectory;
    QString gameHome;
    QString store;
    QString standIns;
};

// Which places a caller needs; the settings file is read only when one of
// them is not given explicitly.
enum Need : quint8 { NeedGame = 1, NeedHome = 2, NeedStore = 4, NeedAll = 7 };

enum class Source : quint8 {
    // Every needed place was given explicitly.
    Explicit,
    // --folder, or the settings file's folder (also one derived from the
    // old shape).
    Folder,
    // The old shape, kept as three places.
    Custom,
    // Nothing chosen yet.
    NotChosen,
    // The settings file cannot be read.
    Unreadable,
    // A move of the folder is running in another Tavern.
    Moving,
};

// A move of the folder whose record is kept because a place it wrote to
// cannot be reached or put right now (foldermove.h). Every start says so.
struct PendingMove {
    QString from;
    QString to;
    // The settings name `to` already.
    bool switched = false;
    // The place Tavern waits for.
    QString waitingFor;
    // What stays where it is if the record is forgotten
    // (tavern folder --forget-move), in a sentence.
    QString leftBehind;
};

struct Layout {
    QString settingsPath;
    Source source = Source::NotChosen;
    // The Tavern folder (Source::Folder), else empty.
    QString folder;
    // The old shape fitted the folder layout: written as "tavernFolder" the
    // next time the settings are written (adoptOldShape does it).
    bool derivedFromOldShape = false;
    // That folder's entries that are not Tavern's (sorted); they stay where
    // they are.
    QStringList foreign;
    Places places;
    QString standIns;
    // Why the settings file cannot be used (Source::Unreadable), or what
    // the recovery of an interrupted move could not do.
    QString problem;
    // A move that waits for a place (resolver step "before answering").
    std::optional<PendingMove> pendingMove;
    // The folder the settings name is not there, or is not the folder with
    // the settings' "tavernFolderId" (another took its place): nothing is
    // installed into it until it is found again or replaced
    // (foldermove.h chooseFolder).
    bool missing = false;
    QString missingReason;
    bool chosen() const { return source == Source::Explicit || source == Source::Folder || source == Source::Custom; }
};

Layout resolve(const Overrides &overrides, quint8 needs = NeedAll);

// What a first run finds in the places Tavern used before the folder
// existed (legacyPlaces), or in the places an old-shape settings file names
// when they cannot be a folder.
struct FoundInstall {
    bool any() const { return game || home || store || token; }
    QString folder;
    Places places;
    bool game = false;
    bool home = false;
    bool store = false;
    bool token = false;
    QString version;
};
FoundInstall findEarlierInstall();

// The sentence a command prints when it needs a place and none is chosen.
QString notChosenMessage(const FoundInstall &found);

} // namespace tavern::locations
