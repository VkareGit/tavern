// SPDX-License-Identifier: GPL-3.0-or-later
#include "folderstate.h"

namespace tavern::app {

FolderState::FolderState(QObject *parent) : QObject(parent) {}

void FolderState::consider(const QString &path, Purpose purpose)
{
    if (path.isEmpty() || m_moving)
        return;
    m_failure.clear();
    m_failureDetail.clear();
    if (m_actions.check)
        m_actions.check(path, purpose);
}

void FolderState::considerUrl(const QUrl &url, Purpose purpose)
{
    if (url.isLocalFile())
        consider(url.toLocalFile(), purpose);
}

void FolderState::useSuggestion()
{
    if (m_checkState != CheckState::Refused || m_suggestionPath.isEmpty())
        return;
    // Starting over was confirmed before the folder was refused; its
    // suggestion goes straight to the same request.
    if (m_purpose == Purpose::Replace) {
        replaceMissing(m_suggestionPath);
        return;
    }
    consider(m_suggestionPath, m_purpose);
}

void FolderState::useRealPath()
{
    if (m_checkState != CheckState::Refused || m_realPath.isEmpty())
        return;
    if (m_purpose == Purpose::Replace) {
        replaceMissing(m_realPath);
        return;
    }
    consider(m_realPath, m_purpose);
}

void FolderState::choose()
{
    // A refusal is final; a warning (the download's room) is the person's
    // to accept, and pressing on is accepting it.
    if (m_checkState != CheckState::Ready || m_purpose != Purpose::Choose || m_moving)
        return;
    m_failure.clear();
    m_failureDetail.clear();
    if (m_actions.choose)
        m_actions.choose(m_candidatePath);
}

void FolderState::keepFound()
{
    if (!m_found || m_moving)
        return;
    m_failure.clear();
    m_failureDetail.clear();
    if (m_actions.keepFound)
        m_actions.keepFound();
}

void FolderState::move()
{
    if (m_checkState != CheckState::Ready || m_purpose != Purpose::Move || !moveAllowed())
        return;
    m_failure.clear();
    m_failureDetail.clear();
    m_moved = false;
    if (m_actions.move)
        m_actions.move(m_candidatePath);
}

void FolderState::cancelMove()
{
    if (m_moving && m_actions.cancelMove)
        m_actions.cancelMove();
}

void FolderState::forget()
{
    if (m_moving)
        return;
    clearCandidate();
    emit changed();
}

void FolderState::clearCandidate()
{
    m_candidate.clear();
    m_candidatePath.clear();
    m_realPath.clear();
    m_checkState = CheckState::Idle;
    m_finding = Finding::None;
    m_warning = Finding::None;
    m_kept.clear();
    m_suggestion.clear();
    m_suggestionPath.clear();
    m_failure.clear();
    m_failureDetail.clear();
}

void FolderState::dismissFailure()
{
    if (m_failure.isEmpty())
        return;
    m_failure.clear();
    m_failureDetail.clear();
    emit changed();
}

void FolderState::setWhere(const Where &where)
{
    m_firstRun = where.firstRun;
    m_custom = where.custom;
    m_current = where.current;
    m_proposed = where.proposed;
    m_temporary = where.temporary;
    emit changed();
}

void FolderState::setFound(const Found &found)
{
    m_found = found.found;
    m_foundFolder = found.folder;
    m_foundVersion = found.version;
    m_foundLogin = found.login;
    emit changed();
}

void FolderState::setChecking(const QString &candidate, const QString &candidatePath, Purpose purpose)
{
    m_purpose = purpose;
    m_candidate = candidate;
    m_candidatePath = candidatePath;
    m_realPath.clear();
    m_checkState = CheckState::Checking;
    m_finding = Finding::None;
    m_warning = Finding::None;
    m_kept.clear();
    m_suggestion.clear();
    m_suggestionPath.clear();
    emit changed();
}

void FolderState::setCheck(const Check &check, Purpose purpose)
{
    m_purpose = purpose;
    m_candidate = check.candidate;
    m_candidatePath = check.candidatePath;
    m_realPath = check.realPath;
    m_finding = check.finding;
    m_warning = check.warning;
    m_freeBytes = check.freeBytes;
    m_neededBytes = check.neededBytes;
    m_downloadBytes = check.downloadBytes;
    m_holdsGame = check.holdsGame;
    m_kept = check.kept;
    m_suggestion = check.suggestion;
    m_suggestionPath = check.suggestionPath;
    m_checkState = check.finding == Finding::None ? CheckState::Ready : CheckState::Refused;
    emit changed();
}

void FolderState::setMoving(bool moving, bool copies)
{
    m_moving = moving;
    m_moveCopies = copies;
    if (moving) {
        m_moveStage = MoveStage::Preparing;
        m_moveDone = 0;
        m_moveTotal = 0;
    }
    emit changed();
}

void FolderState::setMoveProgress(MoveStage stage, double done, double total)
{
    m_moveStage = stage;
    m_moveDone = done;
    m_moveTotal = total;
    emit changed();
}

void FolderState::setMoveAllowed(bool allowed)
{
    if (allowed == m_moveAllowed)
        return;
    m_moveAllowed = allowed;
    emit changed();
}

void FolderState::setFailure(const QString &kind, const QString &detail)
{
    m_failure = kind;
    m_failureDetail = detail;
    emit changed();
}

void FolderState::setMoved(bool moved, const QString &note, const QStringList &kept, const QString &from)
{
    m_moved = moved;
    m_movedNote = moved ? note : QString();
    m_movedKept = moved ? kept : QStringList();
    m_movedFrom = moved ? from : QString();
    if (moved) {
        m_candidate.clear();
        m_candidatePath.clear();
        m_kept.clear();
        m_suggestion.clear();
        m_suggestionPath.clear();
        m_checkState = CheckState::Idle;
    }
    emit changed();
}

void FolderState::forgetMove()
{
    if (!m_pending.pending || m_moving)
        return;
    m_failure.clear();
    m_failureDetail.clear();
    if (m_actions.forgetMove)
        m_actions.forgetMove();
}

void FolderState::findMissingUrl(const QUrl &url)
{
    if (!m_missing || m_moving || !url.isLocalFile())
        return;
    m_failure.clear();
    m_failureDetail.clear();
    if (m_actions.findMissing)
        m_actions.findMissing(url.toLocalFile());
}

void FolderState::replaceMissingUrl(const QUrl &url)
{
    if (url.isLocalFile())
        replaceMissing(url.toLocalFile());
}

void FolderState::replaceMissing(const QString &path)
{
    if (!m_missing || m_moving || path.isEmpty())
        return;
    // A copy: `path` may be the suggestion or the real place cleared below.
    const QString chosen = path;
    // A refusal of the folder tried before is no longer the one to show.
    clearCandidate();
    emit changed();
    if (m_actions.replaceMissing)
        m_actions.replaceMissing(chosen);
}

void FolderState::setPending(const Pending &pending)
{
    m_pending = pending;
    if (!m_pending.pending)
        m_pending = Pending{};
    emit changed();
}

void FolderState::setMissing(bool missing, const QString &detail)
{
    m_missing = missing;
    m_missingDetail = missing ? detail : QString();
    emit changed();
}

} // namespace tavern::app
