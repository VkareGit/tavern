// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The game's own home directory and the process it will be started as.
// Written from our trials with a copy of the game (run under env -i with a throwaway
// HOME, watching what it writes where) and the project's own decision that
// the game gets a home directory of its own. Nothing here starts the game;
// gameLaunch() only describes the process as data.
//
// The game writes macOS-style Library/Preferences straight into $HOME and
// Unity's prefs and Battle.net telemetry into $XDG_CONFIG_HOME, so it gets
// a home of its own, one root holding every directory it could write to:
//
//   <root>                    HOME (Library/Preferences/Blizzard/Hearthstone/options.txt)
//   <root>/.config            XDG_CONFIG_HOME (unity3d/..., Battle.net/...)
//   <root>/.cache             XDG_CACHE_HOME
//   <root>/.local/share       XDG_DATA_HOME
//   <root>/.local/state       XDG_STATE_HOME
//
// These are the XDG defaults relative to HOME, so a library that ignores a
// variable and uses $HOME/.config still lands in the same place. The trials
// saw nothing written to the cache, data or state directories; they are set
// anyway so that a session's own values (pointing into the user's real
// home) never reach the game. Directories are created 0700.

#include "gameprofile.h"
#include "gameresult.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <optional>

namespace tavern::game {

struct GameDirectories {
    QString home;
    QString configHome;
    QString cacheHome;
    QString dataHome;
    QString stateHome;
};

GameDirectories gameDirectoriesUnder(const QString &homeRoot);

// mkdir -p with mode 0700 for every directory it creates (an existing one is
// used as it is); FileError if a part exists and is not a directory.
GameStatus makePrivateDirectories(const QString &path);

// Creates every directory of the layout that is missing (mode 0700); an
// existing one is used as it is. FileError if a path exists and is not a
// directory, or cannot be made.
GameResult<GameDirectories> prepareGameHome(const QString &homeRoot);

// How the game is to be started: the program, no arguments (a real start
// logged in and played with an empty command line),
// the game directory as working directory (client.config and token are read
// from it), and the environment.
struct GameLaunch {
    QString program;
    QStringList arguments;
    QString workingDirectory;
    QProcessEnvironment environment;
};

// The session's environment with HOME, the four XDG_*_HOME variables and
// USER replaced. USER is profile.user.name(), the name the token key is
// derived from (tokencipher.h); everything else (display, sound,
// XDG_RUNTIME_DIR, PATH, LANG) is passed through.
GameLaunch gameLaunch(const GameProfile &profile, const QProcessEnvironment &session);

// --- Graphics quality ------------------------------------------------
//
// The game keeps its options in $HOME/Library/Preferences/Blizzard/
// Hearthstone/options.txt as key=value lines; graphicsquality is Low=0,
// Medium=1, High=2, and a first start does not write the key. When the file
// names no quality, Tavern adds graphicsquality=0 and changes no other line.
// "Names no quality" means: no file, no graphicsquality line (key compared
// without regard to case), or only lines with an empty value (the game
// itself refuses those: "Failed to load line"). Any non-empty value, even
// one outside 0-2, is the user's choice and is left alone.

QString optionsFilePath(const GameDirectories &directories);

inline constexpr qint64 maxOptionsFileSize = 4 * 1024 * 1024;

// The new contents, or nullopt when the existing ones already name a
// quality. `existing` is nullopt when there is no file.
std::optional<QByteArray> optionsWithDefaultQuality(const std::optional<QByteArray> &existing);

enum class GraphicsQualityChange : quint8 { Kept, SetToLow };

// Applies optionsWithDefaultQuality() to the options file, creating its
// directory (0700) and writing it atomically (0644) only when it changes.
GameResult<GraphicsQualityChange> ensureDefaultGraphicsQuality(const GameDirectories &directories);

} // namespace tavern::game
