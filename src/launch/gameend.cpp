// SPDX-License-Identifier: GPL-3.0-or-later
#include "gameend.h"

#include <QDateTime>
#include <QFileInfo>
#include <QTimeZone>

namespace tavern::launch {

QString runStamp(const LaunchSpec &spec, qint64 startedAtMs)
{
    const QString name = QFileInfo(spec.outputLog).fileName();
    if (name.startsWith(QStringLiteral("game-")) && name.endsWith(QStringLiteral(".log"))) {
        const QString stamp = name.mid(5, name.size() - 9);
        if (game::isPlayerLogCopyName(QStringLiteral("player-") + stamp + QStringLiteral(".log")))
            return stamp;
    }
    return QDateTime::fromMSecsSinceEpoch(startedAtMs, QTimeZone::UTC).toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
}

AfterGame afterGame(const LaunchSpec &spec, const ExitReport &report, const QString &loginRecord)
{
    AfterGame after;
    const game::RunLoginLog run = game::readRunLogin(spec.workingDirectory, report.startedAtMs);
    after.login = run.verdict;
    after.loginRun = run.run;
    if (!loginRecord.isEmpty()) {
        const auto recorded = game::recordRunLogin(loginRecord, spec.workingDirectory, run.verdict);
        if (recorded)
            after.loginRecorded = recorded.value();
        else
            after.problems.append(recorded.failure().message);
        after.loginRefused = game::savedLoginRefused(loginRecord, spec.workingDirectory);
    }
    if (!spec.playerLog.isEmpty()) {
        const auto kept = game::keepPlayerLog(spec.playerLog, game::gameLogsFolder(spec.homeRoot), runStamp(spec, report.startedAtMs),
                                              report.startedAtMs);
        if (kept)
            after.playerLog = kept.value();
        else
            after.problems.append(kept.failure().message);
    }
    return after;
}

} // namespace tavern::launch
