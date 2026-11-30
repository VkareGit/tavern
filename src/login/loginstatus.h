// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// `tavern login --status` (task 57): whether a login is saved for the
// Tavern folder in use and whether it can be read for this user, without
// printing it or any part of it. Written from card doc-7 ("Karta: logowanie
// Battle.net i token"), facts 4 and 8, and src/game/tokenplace.h
// savedLogin(), which the window asks too (DRAFT-80: one answer for both).
//
// Exit status, so a script tells the three answers apart without --json:
//   0  saved: a login Tavern saved for this user, which the game reads
//   3  none: no login is saved
//   4  damaged: something is there, but not a login the game would read
//      for this user (saved for another user name, cut short, not
//      Tavern's, a foreign link at <game>/token, or not readable)
//   1  the command itself failed (src/engine/commandline.h): an unknown
//      option, no Tavern folder chosen
// 2 is not used here: `tavern login --callback` uses it for a missing
// address, and `tavern selftest` for an inconclusive run.
//
// With --json the same answer is one object:
//   {"command": "login-status", "gameDir": ..., "state": "saved" | "none"
//    | "damaged", "reason": "" | savedLogin()'s reason name, "path": the
//    file the answer is about, "message": the sentence}

#include <QJsonObject>
#include <QString>
#include <QStringView>

namespace tavern::login {

inline constexpr int loginSavedExit = 0;
inline constexpr int loginNoneExit = 3;
inline constexpr int loginDamagedExit = 4;

struct LoginStatusResult {
    int exitCode = loginNoneExit;
    QString sentence;
    QJsonObject json;
};

// For this process's user (the one the game is started as).
LoginStatusResult loginStatus(const QString &gameDirectory);
LoginStatusResult loginStatus(const QString &gameDirectory, QStringView userName);

} // namespace tavern::login
