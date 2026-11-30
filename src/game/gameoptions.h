// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The settings Tavern writes into the game's own options file before a
// start: graphics quality, the frame rate limit, vertical sync, and
// the sound volumes and switches, screen shake,
// streamer mode, signature card text and narrative autoplay. Written
// from the game's own code (Assembly-CSharp.dll: Option, ClientOption,
// LocalOptions, SoundManager; tools/list_game_options.py lists the names and
// types) and our trials with the game's options file.
//
// What those establish and this file relies on:
//  - The file is $HOME/Library/Preferences/Blizzard/Hearthstone/options.txt
//    of the game's own home (optionsFilePath, gamehome.h), key=value lines.
//  - Names are case-sensitive and the last line of a name wins; a foreign
//    "TargetFrameRate" is another key and stays as it is.
//  - targetframerate and vsync are ints; graphicsquality is 0 Low, 1
//    Medium, 2 High. A missing targetframerate or vsync means "the game
//    decides" (60 fps; vsync on only when the limit equals the screen's
//    refresh rate), so Tavern's "game decides" removes the key.
//  - The game rewrites the whole file when an option changes and does not
//    watch the file while it runs, so Tavern edits it only while the game
//    is stopped (the launch holds the game directory's lock while it does).
//
// Respecting the player's own choice: the game's menu writes the same keys.
// Tavern remembers the value of each of its settings it last applied
// (<home>/.local/state/tavern/options-applied.json) and writes a key only
// when its setting changed since then, so a change made in the game's menu
// stays until the player changes the setting in Tavern again. The first time
// (no record), a setting still at Tavern's default is not written. Two
// exceptions keep a value Tavern wants from vanishing: graphics quality is
// written whenever the file names none (Low draws right on Linux,
// and a game without the key draws Medium), and so is a frame rate limit or
// vsync the player chose in Tavern.
//
// Values: Tavern's settings are ints; each option's spelling in the file
// is the game's own (LocalOptions): a volume is a percent
// written as a fraction with a dot ("0.4"), a switch True or False (the
// game reads true/on/1 as true and writes True/False), the rest a number.
//
// Volumes and the game's migration (LocalOptions.UpgradeClientOptions: on a new profile, or a file
// without clientOptionsVersion 4, the game moves the music volume to
// clamp(x, 0, 0.5) / 0.5 and the master volume to x^0.5714286 when it
// starts; in a trial 0.625 -> 1 and 0.375 -> 0.5709385; a format-4 file kept
// both). So that the game ends with the volume chosen in Tavern, a volume
// written into a file older than format 4 is written as the value the
// migration turns into it: master v^1.75, music v * 0.5 (below format 3).
// The format thresholds are read from the migration step names (V3 music,
// V4 master); only "no version" and "4" were tried on the game.
//
// Editing keeps every other line, comment and blank line where it is: a
// managed key's lines get the new value in place (all of them, so the last
// one, which the game reads, is Tavern's), a missing key is added at the
// end, and "game decides" removes the key's lines and nothing else.

#include "gamehome.h"
#include "gameresult.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QString>

#include <optional>
#include <span>

namespace tavern::game {

enum class GameOption : quint8 {
    GraphicsQuality,
    FrameRateLimit,
    VSync,
    // The sound and the other everyday settings.
    SoundVolume,
    MusicVolume,
    EffectsVolume,
    DialogueVolume,
    AmbienceVolume,
    MonoSound,
    BackgroundSound,
    ScreenShake,
    StreamerMode,
    NarrativeAutoplay,
    SignatureText,
};

// One row of the table of keys Tavern may write.
struct GameOptionKey {
    GameOption option;
    // The exact (case-sensitive) name in options.txt; empty while it is not
    // known, which makes the option unsupported (nothing is written).
    QByteArrayView key;
    // Where the name comes from.
    QLatin1StringView source;
};

// The table. A new option is one row here, one enumerator above and its
// encoding in gameoptions.cpp.
std::span<const GameOptionKey> gameOptionKeys();
// The key of an option; empty when unsupported.
QByteArrayView keyOf(GameOption option);
bool isSupported(GameOption option);
// A short stable name, for messages and the record file.
QString nameOf(GameOption option);

// How an option's int is spelled in the file; `fileVersion` is the file's
// clientOptionsVersion (0 when it names none), for the volume migration
// above.
QByteArray encodeOption(GameOption option, int value, int fileVersion);

// What Tavern's settings ask for one option. nullopt value: "the game
// decides" (the key is removed). `atDefault`: the value is Tavern's own
// default, so a first start does not write it (see above).
struct WantedOption {
    GameOption option = GameOption::GraphicsQuality;
    std::optional<int> value;
    bool atDefault = false;
};

// The file's text after setting (value) or removing (nullopt) exact keys,
// every other line kept as it was; nullopt when nothing changes.
// `existing` is nullopt when there is no file.
std::optional<QByteArray> optionsWithValues(const std::optional<QByteArray> &existing,
                                           const QList<QPair<QByteArray, std::optional<QByteArray>>> &changes);

// The value of the last line whose key is exactly `key`, trimmed; nullopt
// when no such line has a non-empty value.
std::optional<QByteArray> optionValue(QByteArrayView text, QByteArrayView key);

struct AppliedOptions {
    // The keys written or removed this time, as "key=value" or "-key".
    QStringList changed;
    // Options asked for whose key is not known (nothing written for them).
    QList<GameOption> unsupported;
};

inline constexpr char appliedRecordName[] = "options-applied.json";
QString appliedRecordPath(const GameDirectories &directories);

// Applies `wanted` to the options file under `directories` by the rules
// above: the file is written atomically (0644) only when it changes, the
// record whenever Tavern's settings differ from it. The caller makes sure
// the game is not running (it holds the game directory's lock).
GameResult<AppliedOptions> applyGameOptions(const GameDirectories &directories, const QList<WantedOption> &wanted);

} // namespace tavern::game
