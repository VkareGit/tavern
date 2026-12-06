// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The game's logs that help find out why a match did not resume: the
// "detailed network log" switch, and Tavern's copies of the Unity player's
// log after every game.
//
// The switch. The game reads its loggers' settings from log.config in
// $HOME/Library/Preferences/Blizzard/Hearthstone/ (our trial with a copy of
// the game: with the file there, GameNetLogger.log got "D" lines it does
// not have without it; the card on returning to a match, F3 and "Jak
// sprawdzić" 4). GameNetLogger writes from Info by default, and the lines of
// ReconnectMgr are Debug. On, Tavern writes exactly netLogConfig() there:
// one [GameNetLogger] section at level 1 (Debug), to the file only. Never a
// [Login] section: at Debug the login logger writes every fresh login token
// in plain text (OnGenerateWebCredentialsResponse). netLogConfig() is a
// constant, and setNetLog() refuses to write any text with a section other
// than [GameNetLogger] (tests/game pins both).
//
// Whose file: a log.config whose bytes are exactly netLogConfig() is
// Tavern's (On); no file is Off; anything else (another text, a link, not
// a regular file, larger than maxLogConfigBytes) is the user's own setup
// (Foreign), which Tavern never overwrites nor removes: switching on writes
// only where there is no file (a hard link of a finished temporary file,
// so a file that appears meanwhile is kept), switching off removes only a
// file whose bytes are Tavern's.
//
// The copies. Unity keeps only Player.log and Player-prev.log, so two starts
// lose a game's log. After every game Tavern copies this run's Player.log
// (written at or after its start) into gameLogsFolder(), next to the game's
// output it collects there (launchspec.h, game-<time>.log), as
// player-<the same time>.log, mode 0600. At most maxPlayerLogCopy bytes:
// of a longer log the end is kept, after one line that says so. The source
// is opened without following a link and must be a regular file; the
// folder must be a directory, not a link; the copy is made under a
// temporary name and renamed. Only the keptPlayerLogs newest copies stay;
// older ones (regular files with exactly that name shape) are removed. The
// folder is inside the game's home, so moving the Tavern folder moves the
// copies with it.

#include "gameresult.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <optional>

namespace tavern::game {

enum class NetLog : quint8 { Off, On, Foreign };

// "off", "on", "foreign".
QString nameOf(NetLog state);

inline constexpr qint64 maxLogConfigBytes = 64 * 1024;

// <home root>/Library/Preferences/Blizzard/Hearthstone/log.config.
QString logConfigPath(const QString &homeRoot);
// The exact text Tavern writes.
QByteArray netLogConfig();
// Whether every section header of `config` is [GameNetLogger] (compared
// without regard to case or spaces, as anyone reading the file would).
bool onlyNetLogSections(QByteArrayView config);
// What a log.config holds: nullopt when there is none.
NetLog netLogOf(const std::optional<QByteArray> &existing);

GameResult<NetLog> readNetLog(const QString &homeRoot);
// Switches on or off as described above and returns the state after it:
// Foreign when the game has its own setup (nothing changed then).
GameResult<NetLog> setNetLog(const QString &homeRoot, bool on);

inline constexpr int keptPlayerLogs = 5;
inline constexpr qint64 maxPlayerLogCopy = 16 * 1024 * 1024;

// <home root>/.local/state/tavern, where the game's output and the copies
// are.
QString gameLogsFolder(const QString &homeRoot);
// "player-" + stamp + ".log"; stamp as in game-<stamp>.log
// (yyyyMMdd-HHmmss-zzz).
bool isPlayerLogCopyName(QStringView name);

struct KeptPlayerLog {
    // The copy, empty when this run wrote no Player.log.
    QString copy;
    // Only the end of a longer log was kept.
    bool shortened = false;
    // Older copies removed.
    QStringList removed;
};

// Copies `playerLog` as player-<stamp>.log into `folder` when it was
// written at or after `startedAtMs`, then keeps the newest keptPlayerLogs.
GameResult<KeptPlayerLog> keepPlayerLog(const QString &playerLog, const QString &folder, const QString &stamp, qint64 startedAtMs);

} // namespace tavern::game
