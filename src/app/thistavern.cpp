// SPDX-License-Identifier: GPL-3.0-or-later
// How this Tavern is installed, for the window (thistavern.h).
#include "thistavern.h"

namespace tavern::app {

ThisTavern::ThisTavern(QObject *parent) : QObject(parent)
{
    m_bound.setSingleShot(true);
    connect(&m_bound, &QTimer::timeout, this, [this] {
        m_known = true;
        emit changed();
    });
}

void ThisTavern::expectFacts(std::chrono::milliseconds bound)
{
    m_known = false;
    m_bound.start(bound);
    emit changed();
}

bool ThisTavern::stepVisible() const
{
    if (m_answered)
        return false;
    if (m_stage != Stage::Idle)
        return m_work == Work::Installing || m_work == Work::Updating;
    return m_facts.offer != Offer::None;
}

bool ThisTavern::updateNoticeVisible() const
{
    if (m_answered)
        return false;
    if (m_stage != Stage::Idle)
        return m_work == Work::Updating;
    return m_facts.offer == Offer::Update;
}

void ThisTavern::install()
{
    if (m_stage == Stage::Working || m_facts.kind != Kind::File)
        return;
    // From Settings without an offer: only when nothing is installed (an
    // equal or newer copy is not replaced from the window).
    if (m_facts.offer == Offer::None && installed())
        return;
    start(m_facts.offer == Offer::Update ? Work::Updating : Work::Installing);
}

void ThisTavern::remove(bool withGame)
{
    if (m_stage == Stage::Working || m_facts.kind == Kind::Package || m_facts.kind == Kind::Source || !installed() || !m_canRemove)
        return;
    start(withGame ? Work::RemovingWithGame : Work::Removing);
}

void ThisTavern::notNow()
{
    if (m_stage == Stage::Working || m_answered)
        return;
    m_answered = true;
    m_stage = Stage::Idle;
    emit changed();
}

void ThisTavern::dismiss()
{
    if (m_stage == Stage::Working || m_stage == Stage::Idle)
        return;
    // A finished install leaves the first run's step and the update line.
    if (m_stage == Stage::Done)
        m_answered = true;
    m_stage = Stage::Idle;
    m_failureDetail.clear();
    m_leftAlone.clear();
    emit changed();
}

void ThisTavern::setFacts(const Facts &facts)
{
    m_bound.stop();
    if (facts == m_facts && m_known)
        return;
    m_facts = facts;
    m_known = true;
    emit changed();
}

void ThisTavern::setCanRemove(bool can)
{
    if (can == m_canRemove)
        return;
    m_canRemove = can;
    emit changed();
}

void ThisTavern::start(Work work)
{
    m_work = work;
    m_stage = Stage::Working;
    m_failureDetail.clear();
    m_leftAlone.clear();
    emit changed();
    if (m_worker)
        m_worker(work);
    else
        finished(work, {false, QStringLiteral("this window cannot install Tavern"), {}});
}

void ThisTavern::finished(Work work, const Result &result)
{
    if (m_stage != Stage::Working || work != m_work)
        return;
    m_stage = result.ok ? Stage::Done : Stage::Failed;
    m_failureDetail = result.failureDetail;
    m_leftAlone = result.leftAlone;
    emit changed();
    if (result.ok && (work == Work::Removing || work == Work::RemovingWithGame))
        emit removedFromComputer();
}

void ThisTavern::setState(Stage stage, Work work, const QString &failureDetail, const QStringList &leftAlone, bool answered)
{
    m_stage = stage;
    m_work = work;
    m_failureDetail = failureDetail;
    m_leftAlone = leftAlone;
    m_answered = answered;
    emit changed();
}

} // namespace tavern::app
