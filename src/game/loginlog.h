// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Whether the game took the saved login, read from the login log of one of
// its runs, and Tavern's record of the answer, so the window can say
// "Battle.net did not accept the saved login" and offer to log in again.
//
// Written from the game's own code and our trials with a copy of the game
// (the card on returning to a match, sections B and F1): every start
// writes <game dir>/Logs/Hearthstone_YYYY_MM_DD_HH_MM_SS/Login.log, one line
// per event, "I 17:51:22.6982900 <text>". The texts below are the game's
// own (Assembly-CSharp.dll, LoginService and DesktopLoginTokenFetcher); in
// the order a run writes them:
//
//   Beginning processing login challenges                  the login starts
//   Processing challenge, previous login challenge attempts N
//                                                          Battle.net asked
//   LoginService LoginService.UpdateStatus:Success         a token was handed over
//   LoginService LoginService.UpdateStatus:Failure         none could be
//   Multiple attempts likely failed with same auth token, clearing authentication data
//   A repeated token was retrieved when disallowed. Setting to null token for failure
//   Failed to get token to respond to login challenge      the login gave up
//   We are now logged in, stopping processing challenges   logged in
//
// The verdict is the last of these that decides it:
//  - "We are now logged in"                    LoggedIn;
//  - "Multiple attempts…" or "A repeated token…" Refused: both are written
//    only after the same token was handed over and not accepted (with a
//    made-up token: Success, Success, Multiple attempts, five times A
//    repeated token, Failed to get token);
//  - "Failed to get token…"                    Refused when a token was
//    handed over earlier in the log (UpdateStatus:Success), else NoLogin:
//    without a saved login the game logs Failure five times and then the
//    same line;
//  - none of them: Unknown once Battle.net asked (the game ended in the
//    middle), NoNetwork when the login started and Battle.net never asked
//    (no network, the server not reached; also a game closed in its first
//    seconds), Unknown when the log does not even say the login started.
//
// Only Refused raises the notice; nothing else changes what Tavern says.
//
// Privacy: the reader only looks for these texts, line by line, and
// returns a verdict. No line, no time and nothing else of the log is kept,
// copied, logged or shown, and the token file is only looked at with
// stat(2) (its time and size), never read.
//
// The log is not Tavern's: a file the game wrote, which anything else on the
// computer could have replaced. It is opened without following links, must
// be a regular file, and only its last maxLoginLogBytes are read (from the
// first whole line on); lines longer than maxLoginLogLine never match.
//
// The record, in Tavern's own state ($XDG_STATE_HOME/tavern/game-login.json,
// never in the game's files), keeps the last verdict that said something
// about the saved login (LoggedIn or Refused), when it was taken and the
// saved login's file time and size at that moment. The login counts as
// refused only while the saved login is that same file: a new login (in the
// window or any other way) replaces the file, and a logout removes it, so
// the notice goes away without the game and without anything to clear.
// A run that ends LoggedIn replaces a Refused record (a false alarm undoes
// itself); NoLogin, NoNetwork and Unknown leave the record as it was.

#include "gameresult.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QDateTime>
#include <QString>
#include <QtGlobal>

#include <optional>

namespace tavern::game {

enum class RunLogin : quint8 { Unknown, LoggedIn, Refused, NoLogin, NoNetwork };

// "unknown", "logged-in", "refused", "no-login", "no-network".
QString nameOf(RunLogin verdict);
std::optional<RunLogin> runLoginNamed(QStringView name);

inline constexpr qint64 maxLoginLogBytes = 4 * 1024 * 1024;
inline constexpr qsizetype maxLoginLogLine = 4096;

// The verdict of a login log's text, as above. Total: any bytes give a
// verdict.
RunLogin classifyLoginLog(QByteArrayView text);

struct RunLoginLog {
    RunLogin verdict = RunLogin::Unknown;
    // The run's directory under Logs/, empty when none was found.
    QString run;
};

// The run of the game started at `startedAtMs` (milliseconds since the
// epoch) from `gameDirectory`: the newest Logs/Hearthstone_* directory
// whose Login.log was written at or after that start (two seconds of
// slack). None, a link, or a log that cannot be read: Unknown.
RunLoginLog readRunLogin(const QString &gameDirectory, qint64 startedAtMs);

// The saved login's file as stat(2) sees it: modification time in
// nanoseconds and size. nullopt when there is none.
struct LoginStamp {
    qint64 modifiedNs = 0;
    qint64 size = 0;
    bool operator==(const LoginStamp &) const = default;
};
std::optional<LoginStamp> savedLoginStamp(const QString &gameDirectory);

struct LoginRecord {
    RunLogin verdict = RunLogin::Unknown;
    QDateTime at;
    std::optional<LoginStamp> login;
};

inline constexpr qint64 maxLoginRecordBytes = 4096;

// $XDG_STATE_HOME/tavern/game-login.json.
QString defaultLoginRecordPath();
QByteArray loginRecordBytes(const LoginRecord &record);
// nullopt for anything that is not a record this Tavern writes.
std::optional<LoginRecord> parseLoginRecord(QByteArrayView bytes);
std::optional<LoginRecord> readLoginRecord(const QString &path);

// Keeps `verdict` for the saved login of `gameDirectory` when it says
// something about it (LoggedIn, Refused); true when the record was written.
// Creates the record's directory (0700); the file is 0600, replaced
// atomically.
GameResult<bool> recordRunLogin(const QString &recordPath, const QString &gameDirectory, RunLogin verdict,
                                const QDateTime &at = QDateTime::currentDateTimeUtc());

// Whether the game refused the login saved now: the record says Refused
// and the saved login is the file it was then.
bool savedLoginRefused(const QString &recordPath, const QString &gameDirectory);

} // namespace tavern::game
