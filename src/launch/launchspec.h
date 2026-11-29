#pragma once

// The complete description of one start of the game, as data: what runs,
// with which arguments, where, with which environment, and where its output
// goes. Built from src/game's gameLaunch() (card doc-8 F1, F2, F3; decision
// 10: the game's own HOME and XDG directories, USER = the name the token
// was encrypted for) plus the user's launch settings. Nothing here starts a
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
//  * the default-Low graphics rule of src/game (doc-8 F7): on by default,
//    applied just before the start; a value the user chose stays.

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include "gameprofile.h"
#include "launchresult.h"

namespace tavern::launch {

struct LaunchSettings {
    QString commandPrefix;
    QStringList extraEnvironment;
    bool defaultLowGraphics = true;
    // Arguments for the game itself (none for normal play, doc-8 F2).
    QStringList gameArguments;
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
    // The game's stdout and stderr go here (appended), under the game home.
    QString outputLog;
    // Where Unity writes Player.log: the -logFile argument if given, else
    // $XDG_CONFIG_HOME/unity3d/<company>/<product>/Player.log with the names
    // of Bin/Hearthstone_Data/app.info (doc-8 F6).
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

// Creates the game's home (src/game prepareGameHome), the output log's
// directory, and applies the graphics rule when the spec asks for it.
// Returns whether the rule changed options.txt.
LaunchResult<bool> prepareLaunch(const LaunchSpec &spec);

// The default home root: ${XDG_DATA_HOME:-~/.local/share}/tavern/game-home,
// inside Tavern's own data (decision-10), never the user's home itself.
QString defaultGameHomeRoot();

} // namespace tavern::launch
