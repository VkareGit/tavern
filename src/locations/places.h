// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where Tavern keeps things: one folder, the Tavern folder, chosen
// on the first run, holds everything Tavern downloads or writes for the
// game; only the settings file, which names that folder, stays in the
// configuration directory.
//
//   <Tavern folder>/
//     .tavern-folder               this file marks the folder as Tavern's
//                                  ({"format": 1, "id": "<hex>"}, the id the
//                                  settings name too; a copy made by a move
//                                  also names the move)
//     hearthstone/                 the game directory (src/install/installer.h)
//     .hearthstone.tavern-token    the saved login, beside the game directory
//                                  (src/game/tokenplace.h)
//     .hearthstone.tavern/         the installer's side directory and the
//                                  lock, only while they are needed
//                                  (src/launch/installlock.h)
//     game-home/                   the game's own HOME
//     store/                       the download store (src/engine/objectstore.h)
//
// The chosen folder is always the parent of the game directory, never the
// game directory itself, so nothing Tavern makes beside the game directory
// (the token, the side directory, the lock) lies outside the choice.
//
// Written from the XDG base directory specification for the defaults (below)
// and otherwise from no outside source: the layout is the project's own
// design.
//
// Defaults follow the XDG base directory specification
// (https://specifications.freedesktop.org/basedir-spec/latest/): a variable
// that is unset or not an absolute path counts as unset.
//
//   the settings file        $XDG_CONFIG_HOME/tavern/settings.json
//   the proposed folder      ~/Games/Tavern, a visible folder in the home
//                            directory's Games folder (foldercheck.h
//                            proposedFolder takes Tavern-2, ... when that
//                            name is someone else's)
//   an earlier install       $XDG_DATA_HOME/tavern, which earlier versions
//                            proposed; still looked into and kept where it
//                            is when found (resolver.h findEarlierInstall)
//   before the folder, the store $XDG_CACHE_HOME/tavern/store (found and moved
//                            into the folder when an older install is kept)

#include <QString>
#include <QStringList>

namespace tavern::locations {

inline constexpr char gameDirectoryName[] = "hearthstone";
inline constexpr char gameHomeName[] = "game-home";
inline constexpr char storeName[] = "store";
inline constexpr char markerName[] = ".tavern-folder";

// The three places the game needs. A field is empty where it is not known.
struct Places {
    QString gameDirectory;
    QString gameHome;
    QString store;
    bool operator==(const Places &) const = default;
};

// $XDG_CONFIG_HOME/tavern/settings.json
QString defaultSettingsPath();
// ~/Games: the folder the first run proposes the Tavern folder in.
QString gamesFolder();
// $XDG_DATA_HOME/tavern: where earlier versions kept things and what they
// proposed; only looked into for an earlier install now.
QString legacyFolder();
// Where Tavern kept things before the Tavern folder existed:
// $XDG_DATA_HOME/tavern/hearthstone and .../game-home, and the store in
// $XDG_CACHE_HOME/tavern/store.
Places legacyPlaces();
// The stand-ins the installer copies into the game: stubs/ beside the
// program (and so inside the package, not the Tavern folder).
QString defaultStandIns();

// The places inside a Tavern folder.
Places placesIn(const QString &folder);

// An absolute, clean path; relative paths are taken from the current
// directory.
QString absolutePath(const QString &path);
// The path as a person reads it: the home directory as "~".
QString shownPath(const QString &path);
// Whether `inner` is `outer` or lies below it, by their text (both clean
// absolute paths).
bool isSameOrBelow(const QString &inner, const QString &outer);

// What a folder holds that shows it is Tavern's (an empty folder is none of
// these): the marker, a game directory with Tavern's install state, a store
// with its own marker, or a saved login beside the game directory. Each is
// looked at without following links: a link named like one is no evidence.
// A directory that merely has one of Tavern's names
// ("hearthstone", "game-home", "store") is no evidence either.
struct FolderContents {
    bool exists = false;
    bool directory = false;
    bool empty = false;
    bool marker = false;
    bool installState = false;
    bool store = false;
    bool token = false;
    // The id the marker carries; empty when it has none.
    QString markerId;
    // Entries that are neither Tavern's own names nor its markers.
    QStringList foreign;
    bool tavern() const { return marker || installState || store; }
    // Positive evidence that a folder with something in it is Tavern's.
    bool evidence() const { return tavern() || token; }
};
FolderContents lookInto(const QString &folder);

// Whether `name` is one Tavern itself puts into a Tavern folder.
bool isOwnName(const QString &name);

// Writes the marker into an existing folder (atomically, 0644) with the
// folder's id, and the move id when a move made the folder. An empty string
// or why it failed.
QString writeMarker(const QString &folder, const QString &moveId = {}, const QString &folderId = {});
// The marker's bytes for these ids (what writeMarker writes).
QByteArray markerBytes(const QString &moveId, const QString &folderId);
// The move id the marker names; empty when none (or no marker).
QString markerMoveId(const QString &folder);
// A new random id (16 hex digits) for a folder or a move.
QString newId();

} // namespace tavern::locations
