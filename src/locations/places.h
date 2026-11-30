// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where Tavern keeps things (task 70): one folder, the Tavern folder, chosen
// on the first run, holds everything Tavern downloads or writes for the
// game; only the settings file, which names that folder, stays in the
// configuration directory.
//
//   <Tavern folder>/
//     .tavern-folder               this file marks the folder as Tavern's
//                                  ({"format": 1}; a copy made by a move
//                                  also names the move)
//     hearthstone/                 the game directory (src/install/installer.h)
//     .hearthstone.tavern-token    the saved login, beside the game directory
//                                  (src/game/tokenplace.h)
//     .hearthstone.tavern/         the installer's side directory and the
//                                  lock, only while they are needed
//                                  (src/launch/installlock.h)
//     game-home/                   the game's own HOME (decision 10)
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
//   the proposed folder      $XDG_DATA_HOME/tavern
//   before task 70 the store $XDG_CACHE_HOME/tavern/store (found and moved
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
// $XDG_DATA_HOME/tavern: the folder the first run proposes.
QString defaultFolder();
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
// with its own marker, or a saved login beside the game directory.
struct FolderContents {
    bool exists = false;
    bool directory = false;
    bool empty = false;
    bool marker = false;
    bool installState = false;
    bool store = false;
    bool token = false;
    // Entries that are neither Tavern's own names nor its markers.
    QStringList foreign;
    bool tavern() const { return marker || installState || store; }
};
FolderContents lookInto(const QString &folder);

// Writes the marker into an existing folder (atomically, 0644); the move id
// is written when a move made the folder. An empty string or why it failed.
QString writeMarker(const QString &folder, const QString &moveId = {});
// The move id the marker names; empty when none (or no marker).
QString markerMoveId(const QString &folder);

} // namespace tavern::locations
