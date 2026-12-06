// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What Tavern does once a game it started has ended, the same for
// `tavern launch` and the window: it reads that run's login log for
// whether Battle.net took the saved login and keeps the answer in its own
// state (src/game/loginlog.h), and it keeps a copy of the run's Player.log
// next to the game's output (src/game/gamelogs.h). Neither stops the other,
// and neither can make the end of a game fail: what went wrong is said in
// `problems`, in English, naming the file.

#include "gamelogs.h"
#include "gameprocess.h"
#include "launchspec.h"
#include "loginlog.h"

#include <QString>
#include <QStringList>

namespace tavern::launch {

struct AfterGame {
    game::RunLogin login = game::RunLogin::Unknown;
    // The run's directory under the game's Logs/, empty when none was found.
    QString loginRun;
    // The login record was written (a verdict about the saved login).
    bool loginRecorded = false;
    // Whether the game refused the login saved now, after the record.
    bool loginRefused = false;
    game::KeptPlayerLog playerLog;
    QStringList problems;
};

// The copy's time stamp: the one in the output log's name
// (game-<stamp>.log), so both files of a run share it; else the start's
// time in UTC.
QString runStamp(const LaunchSpec &spec, qint64 startedAtMs);

// `loginRecord` empty: the login is read but not recorded.
AfterGame afterGame(const LaunchSpec &spec, const ExitReport &report, const QString &loginRecord);

} // namespace tavern::launch
