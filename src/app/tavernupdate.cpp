// SPDX-License-Identifier: GPL-3.0-or-later
// Updating Tavern itself, for the window (tavernupdate.h).
#include "tavernupdate.h"

namespace tavern::app {

TavernUpdate::TavernUpdate(QObject *parent) : QObject(parent) {}

void TavernUpdate::start()
{
    if (m_stage == Stage::Working || m_stage == Stage::Done || m_offered.isEmpty() || m_blockedBy != BlockedBy::Nothing)
        return;
    if (m_mode != Mode::Replace && m_mode != Mode::Beside)
        return;
    m_stage = Stage::Working;
    m_step = Step::Checking;
    m_version = m_offered;
    m_done = m_total = m_speed = 0;
    m_failureKind.clear();
    m_failureDetail.clear();
    emit changed();
    emit progressChanged();
    if (m_startWork)
        m_startWork();
    else
        finished(Stage::Failed, QStringLiteral("io"), QStringLiteral("this window cannot update Tavern"));
}

void TavernUpdate::cancel()
{
    if (!canCancel())
        return;
    if (m_cancelWork)
        m_cancelWork();
}

void TavernUpdate::dismiss()
{
    if (m_stage != Stage::Failed && m_stage != Stage::Cancelled)
        return;
    m_stage = Stage::Idle;
    m_failureKind.clear();
    m_failureDetail.clear();
    emit changed();
}

void TavernUpdate::setOffered(const QString &version)
{
    if (version == m_offered)
        return;
    m_offered = version;
    if (m_stage == Stage::Idle)
        m_version = version;
    emit changed();
}

void TavernUpdate::setMode(Mode mode, const QString &besideFolder)
{
    if (mode == m_mode && besideFolder == m_besideFolder)
        return;
    m_mode = mode;
    m_besideFolder = besideFolder;
    emit changed();
}

void TavernUpdate::setBlockedBy(BlockedBy blockedBy)
{
    if (blockedBy == m_blockedBy)
        return;
    m_blockedBy = blockedBy;
    emit changed();
}

void TavernUpdate::setStep(Step step)
{
    if (m_stage != Stage::Working || step == m_step)
        return;
    m_step = step;
    emit changed();
}

void TavernUpdate::setProgress(double done, double total, double speed)
{
    if (done == m_done && total == m_total && speed == m_speed)
        return;
    m_done = done;
    m_total = total;
    m_speed = speed;
    emit progressChanged();
}

void TavernUpdate::finished(Stage stage, const QString &kind, const QString &detail)
{
    if (m_stage != Stage::Working)
        return;
    if (stage == Stage::Done) {
        // The window stays up only to say it restarts.
        m_stage = Stage::Done;
        m_step = Step::Restarting;
        emit changed();
        emit restartWanted();
        return;
    }
    m_stage = stage == Stage::Cancelled ? Stage::Cancelled : Stage::Failed;
    m_failureKind = m_stage == Stage::Failed ? kind : QString();
    m_failureDetail = m_stage == Stage::Failed ? detail : QString();
    emit changed();
}

void TavernUpdate::setState(Stage stage, Step step, const QString &version, const QString &kind, const QString &detail)
{
    m_stage = stage;
    m_step = step;
    if (!version.isEmpty())
        m_version = version;
    m_failureKind = kind;
    m_failureDetail = detail;
    emit changed();
}

} // namespace tavern::app
