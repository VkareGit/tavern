// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The complete description of one start of the game, as data: what runs,
// with which arguments, where, with which environment, and where its output
// goes. Built from src/game's gameLaunch() (the game's own HOME and XDG
// directories, USER = the name the token was encrypted for; see
// src/game/gamehome.h for the sources) plus the user's launch settings. Nothing here starts a
// process; gameprocess.h does.
//
// User settings:
//  * a command prefix such as `gamescope -f --` or `mangohud`. It is split
//    into words here, never by a shell: words are separated by spaces or
//    tabs, '...' and "..." group a word, and a backslash outside single
//    quotes takes the next character literally. Nothing is expanded ($VAR,
//    ~, globs, ;, |, && are ordinary characters), so a setting can never
//    run anything but the program it names. The first word is looked up in
//    the game's PATH before the start (PrefixNotFound).
//  * extra environment variables, NAME=VALUE, applied over the session's.
//    Tavern refuses to let them change HOME, the four XDG_*_HOME variables
//    or USER (InvalidSetting): those carry the game's home and the token's
//    user name, and changing them breaks the login or writes into the
//    user's real home.
//  * the default-Low graphics rule of src/game: on by default,
//    applied just before the start; a value the user chose stays.
//  * graphics quality, frame rate limit and vertical sync from Tavern's
//    settings (src/game/gameoptions.h): written into the
//    game's options file by prepareLaunch, under the game directory's lock,
//    only where the setting changed since Tavern last applied it, so a
//    choice made in the game's own menu stays. When any of them is given,
//    it replaces the default-Low rule (the graphics entry carries it).

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include "gameoptions.h"
#include "gameprofile.h"
#include "launchresult.h"

namespace tavern::launch {

struct LaunchSettings {
    QString commandPrefix;
    QStringList extraEnvironment;
    bool defaultLowGraphics = true;
    // Arguments for the game itself (none for normal play).
    QStringList gameArguments;
    // The settings for the game's options file; empty: only the rule above.
    QList<game::WantedOption> gameOptions;
};

struct LaunchSpec {
    // What QProcess runs: the prefix's program if there is one, else the game.
    QString program;
    QStringList arguments;
    QString workingDirectory;
    QProcessEnvironment environment;

    // The parts, for display and --json.
    QString gameExecutable;
    QStringList prefix;
    QString homeRoot;
    bool defaultLowGraphics = true;
    QList<game::WantedOption> gameOptions;
    // The game's stdout and stderr go here (appended), under the game home.
    QString outputLog;
    // Where Unity writes Player.log: the -logFile argument if given, else
    // $XDG_CONFIG_HOME/unity3d/<company>/<product>/Player.log with the names
    // of Bin/Hearthstone_Data/app.info.
    QString playerLog;
};

// Splits a prefix as described above; InvalidSetting for an unterminated
// quote or a trailing backslash.
LaunchResult<QStringList> splitCommandPrefix(const QString &prefix);

// The variables Tavern sets itself and extras may not override.
const QStringList &managedVariables();

// The launch for `profile`. `session` is the environment to start from (the
// user's session for play, a minimal one for the self-test). `outputLog`
// empty means <home>/.local/state/tavern/game-<UTC time>.log.
LaunchResult<LaunchSpec> buildLaunchSpec(const game::GameProfile &profile, const QProcessEnvironment &session,
                                         const LaunchSettings &settings, const QString &outputLog = {});

// What prepareGame changed in the game's options file.
struct PreparedLaunch {
    // The default-Low rule wrote graphicsquality=0.
    bool graphicsSetToLow = false;
    // The keys the settings wrote or removed ("vsync=0", "-targetframerate").
    QStringList optionsChanged;
    // Settings whose key in options.txt is not known (nothing written).
    QList<game::GameOption> unsupported;
};

// Creates the game's home (src/game prepareGameHome), the output log's
// directory, and applies the graphics rule or the game options of the
// spec. The game must not be running: the caller holds the game
// directory's lock (tavern launch and the window do).
LaunchResult<PreparedLaunch> prepareGame(const LaunchSpec &spec);
// The same; true when options.txt changed.
LaunchResult<bool> prepareLaunch(const LaunchSpec &spec);

// ${XDG_DATA_HOME:-~/.local/share}/tavern/game-home: the game's home in
// the folder earlier versions of Tavern used (locations::legacyPlaces),
// never the user's home itself. Only `tavern launch` without --home takes
// it (launchcommands.h); the window uses the game-home of the Tavern folder
// (locations::placesIn), so a game directory in a Tavern folder is launched
// from the command line with --home <Tavern folder>/game-home.
QString defaultGameHomeRoot();

} // namespace tavern::launch
