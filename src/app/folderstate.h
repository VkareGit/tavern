// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the window knows about the Tavern folder, for the first-run
// page and the settings page's "Game folder" section. Like Settings it only
// holds state and passes requests on: the backend checks folders, chooses,
// keeps an earlier install and moves (RealBackend through src/locations,
// FakeBackend from its scripts) and reports back here.
//
// Paths reach QML as a person reads them (the home directory as "~");
// sizes as doubles, as QML numbers are. A finding is one of the kinds of
// src/locations/foldercheck.h, in the same order; the QML says it in a
// sentence of its own.

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>

namespace tavern::app {

class FolderState : public QObject {
    Q_OBJECT
    // No folder chosen yet: the window shows the first-run page.
    Q_PROPERTY(bool firstRun READ firstRun NOTIFY changed)
    // The settings name separate places (the shape before the Tavern folder).
    Q_PROPERTY(bool custom READ custom NOTIFY changed)
    Q_PROPERTY(QString current READ current NOTIFY changed)
    // The folder shown was given with --folder for this run only: it is
    // not the saved one and is not moved from the window.
    Q_PROPERTY(bool temporary READ temporary NOTIFY changed)
    Q_PROPERTY(QString proposed READ proposed NOTIFY changed)

    // The folder being looked at, for a first choice or for a move.
    Q_PROPERTY(Purpose purpose READ purpose NOTIFY changed)
    Q_PROPERTY(QString candidate READ candidate NOTIFY changed)
    Q_PROPERTY(QString candidatePath READ candidatePath NOTIFY changed)
    Q_PROPERTY(QString realPath READ realPath NOTIFY changed)
    Q_PROPERTY(CheckState checkState READ checkState NOTIFY changed)
    Q_PROPERTY(Finding finding READ finding NOTIFY changed)
    Q_PROPERTY(Finding warning READ warning NOTIFY changed)
    Q_PROPERTY(double freeBytes READ freeBytes NOTIFY changed)
    Q_PROPERTY(double neededBytes READ neededBytes NOTIFY changed)
    Q_PROPERTY(double downloadBytes READ downloadBytes NOTIFY changed)
    // The candidate already holds a game Tavern installed.
    Q_PROPERTY(bool holdsGame READ holdsGame NOTIFY changed)
    // A move: the entries of the folder in use that are not Tavern's and
    // stay where they are (src/locations/foldermove.h), sorted.
    Q_PROPERTY(QStringList kept READ kept NOTIFY changed)
    // A candidate refused as it is, whose new subfolder passed the same
    // check (src/locations/foldercheck.h): as shown, and its full path.
    Q_PROPERTY(QString suggestion READ suggestion NOTIFY changed)
    Q_PROPERTY(QString suggestionPath READ suggestionPath NOTIFY changed)

    // An install from before the folder existed, found on a first run.
    Q_PROPERTY(bool found READ found NOTIFY changed)
    Q_PROPERTY(QString foundFolder READ foundFolder NOTIFY changed)
    Q_PROPERTY(QString foundVersion READ foundVersion NOTIFY changed)
    Q_PROPERTY(bool foundLogin READ foundLogin NOTIFY changed)

    // A move, or a choice that moves an earlier install.
    Q_PROPERTY(bool moving READ moving NOTIFY changed)
    Q_PROPERTY(MoveStage moveStage READ moveStage NOTIFY changed)
    Q_PROPERTY(double moveDone READ moveDone NOTIFY changed)
    Q_PROPERTY(double moveTotal READ moveTotal NOTIFY changed)
    Q_PROPERTY(bool moveCopies READ moveCopies NOTIFY changed)
    // Whether a move may start now (no game, install, check or login).
    Q_PROPERTY(bool moveAllowed READ moveAllowed NOTIFY changed)

    // The last choice or move that failed: what kind ("io", "settings",
    // "game-running", ...) and the engine's words, for the details.
    Q_PROPERTY(QString failure READ failure NOTIFY changed)
    Q_PROPERTY(QString failureDetail READ failureDetail NOTIFY changed)
    // The last move ended well (cleared when another starts).
    Q_PROPERTY(bool moved READ moved NOTIFY changed)
    // What that move left in the old folder (files that changed or came in
    // after the copy was checked), in the engine's words; empty when nothing.
    Q_PROPERTY(QString movedNote READ movedNote NOTIFY changed)
    // What stayed in the old folder because it is not Tavern's, and where
    // that folder is (as shown).
    Q_PROPERTY(QStringList movedKept READ movedKept NOTIFY changed)
    Q_PROPERTY(QString movedFrom READ movedFrom NOTIFY changed)

    // A move whose record is kept because a place it wrote to cannot be
    // reached (src/locations/foldermove.h): the place
    // Tavern waits for, what stays there if the move is forgotten, and the
    // engine's whole sentence for the details. The folder in use works.
    Q_PROPERTY(bool pendingMove READ pendingMove NOTIFY changed)
    Q_PROPERTY(QString pendingWaitingFor READ pendingWaitingFor NOTIFY changed)
    Q_PROPERTY(QString pendingLeftBehind READ pendingLeftBehind NOTIFY changed)
    Q_PROPERTY(QString pendingDetail READ pendingDetail NOTIFY changed)
    // The folder the settings name is not there, or another folder is in
    // its place: nothing can be installed or played until it is found
    // again (only the folder Tavern chose is taken back) or replaced.
    Q_PROPERTY(bool missing READ missing NOTIFY changed)
    Q_PROPERTY(QString missingDetail READ missingDetail NOTIFY changed)

public:
    // Find: the missing folder, at another place; Replace: start over with
    // another folder while it is missing.
    enum class Purpose { Choose, Move, Find, Replace };
    Q_ENUM(Purpose)
    enum class CheckState { Idle, Checking, Ready, Refused };
    Q_ENUM(CheckState)
    enum class Finding {
        None,
        NotAbsolute,
        Root,
        Home,
        ContainsHome,
        ThroughLink,
        InsideGame,
        InsideStore,
        SameAsCurrent,
        InsideCurrent,
        ContainsCurrent,
        NotADirectory,
        Foreign,
        NotEmpty,
        TargetIsMount,
        NotWritable,
        NoHardLinks,
        NoSymlinks,
        NoRoom,
        LittleRoom,
    };
    Q_ENUM(Finding)
    enum class MoveStage { Preparing, Copying, Comparing, Removing, Done };
    Q_ENUM(MoveStage)

    // What the backend does for each request.
    struct Actions {
        std::function<void(const QString &path, Purpose purpose)> check;
        std::function<void(const QString &path)> choose;
        std::function<void()> keepFound;
        std::function<void(const QString &path)> move;
        std::function<void()> cancelMove;
        std::function<void()> forgetMove;
        std::function<void(const QString &path)> findMissing;
        std::function<void(const QString &path)> replaceMissing;
    };

    explicit FolderState(QObject *parent = nullptr);
    void setActions(Actions actions) { m_actions = std::move(actions); }

    bool firstRun() const { return m_firstRun; }
    bool custom() const { return m_custom; }
    QString current() const { return m_current; }
    bool temporary() const { return m_temporary; }
    QString proposed() const { return m_proposed; }
    Purpose purpose() const { return m_purpose; }
    QString candidate() const { return m_candidate; }
    QString candidatePath() const { return m_candidatePath; }
    QString realPath() const { return m_realPath; }
    CheckState checkState() const { return m_checkState; }
    Finding finding() const { return m_finding; }
    Finding warning() const { return m_warning; }
    double freeBytes() const { return m_freeBytes; }
    double neededBytes() const { return m_neededBytes; }
    double downloadBytes() const { return m_downloadBytes; }
    bool holdsGame() const { return m_holdsGame; }
    QStringList kept() const { return m_kept; }
    QString suggestion() const { return m_suggestion; }
    QString suggestionPath() const { return m_suggestionPath; }
    bool found() const { return m_found; }
    QString foundFolder() const { return m_foundFolder; }
    QString foundVersion() const { return m_foundVersion; }
    bool foundLogin() const { return m_foundLogin; }
    bool moving() const { return m_moving; }
    MoveStage moveStage() const { return m_moveStage; }
    double moveDone() const { return m_moveDone; }
    double moveTotal() const { return m_moveTotal; }
    bool moveCopies() const { return m_moveCopies; }
    bool moveAllowed() const { return m_moveAllowed && !m_moving && !m_temporary && !m_pending.pending && !m_missing; }
    QString failure() const { return m_failure; }
    QString failureDetail() const { return m_failureDetail; }
    bool moved() const { return m_moved; }
    QString movedNote() const { return m_movedNote; }
    QStringList movedKept() const { return m_movedKept; }
    QString movedFrom() const { return m_movedFrom; }
    bool pendingMove() const { return m_pending.pending; }
    QString pendingWaitingFor() const { return m_pending.waitingFor; }
    QString pendingLeftBehind() const { return m_pending.leftBehind; }
    QString pendingDetail() const { return m_pending.detail; }
    bool missing() const { return m_missing; }
    QString missingDetail() const { return m_missingDetail; }

    // The window's requests.
    Q_INVOKABLE void consider(const QString &path, tavern::app::FolderState::Purpose purpose);
    Q_INVOKABLE void considerUrl(const QUrl &url, tavern::app::FolderState::Purpose purpose);
    // Looks at the suggested subfolder instead, for the same purpose; the
    // flow goes on as for any folder looked at (its confirmation too). A
    // folder refused for starting over (Replace) is not looked at first: its
    // suggestion is chosen at once, as the start over was confirmed already.
    Q_INVOKABLE void useSuggestion();
    // The same for the real place of a folder refused as reached through a
    // link.
    Q_INVOKABLE void useRealPath();
    Q_INVOKABLE void choose();
    Q_INVOKABLE void keepFound();
    Q_INVOKABLE void move();
    Q_INVOKABLE void cancelMove();
    // Forgets the folder looked at for a move (the settings page's Cancel).
    Q_INVOKABLE void forget();
    Q_INVOKABLE void dismissFailure();
    // Stops waiting for the pending move (after the window asked).
    Q_INVOKABLE void forgetMove();
    // The missing folder found at `url`, or another folder to start over
    // with (the folder picker's answer).
    Q_INVOKABLE void findMissingUrl(const QUrl &url);
    Q_INVOKABLE void replaceMissingUrl(const QUrl &url);

    // The backend's reports.
    struct Where {
        bool firstRun = false;
        bool custom = false;
        QString current;
        QString proposed;
        bool temporary = false;
    };
    void setWhere(const Where &where);
    struct Found {
        bool found = false;
        QString folder;
        QString version;
        bool login = false;
    };
    void setFound(const Found &found);
    struct Check {
        QString candidate;
        QString candidatePath;
        QString realPath;
        Finding finding = Finding::None;
        Finding warning = Finding::None;
        double freeBytes = -1;
        double neededBytes = 0;
        double downloadBytes = 0;
        bool holdsGame = false;
        QStringList kept;
        QString suggestion;
        QString suggestionPath;
    };
    void setChecking(const QString &candidate, const QString &candidatePath, Purpose purpose);
    void setCheck(const Check &check, Purpose purpose);
    void setMoving(bool moving, bool copies);
    void setMoveProgress(MoveStage stage, double done, double total);
    void setMoveAllowed(bool allowed);
    void setFailure(const QString &kind, const QString &detail);
    void setMoved(bool moved, const QString &note = {}, const QStringList &kept = {}, const QString &from = {});
    struct Pending {
        bool pending = false;
        QString waitingFor;
        QString leftBehind;
        QString detail;
    };
    void setPending(const Pending &pending);
    void setMissing(bool missing, const QString &detail = {});

signals:
    void changed();

private:
    void clearCandidate();
    void replaceMissing(const QString &path);

    Actions m_actions;
    bool m_firstRun = false;
    bool m_custom = false;
    QString m_current;
    QString m_proposed;
    bool m_temporary = false;
    Purpose m_purpose = Purpose::Choose;
    QString m_candidate;
    QString m_candidatePath;
    QString m_realPath;
    CheckState m_checkState = CheckState::Idle;
    Finding m_finding = Finding::None;
    Finding m_warning = Finding::None;
    double m_freeBytes = -1;
    double m_neededBytes = 0;
    double m_downloadBytes = 0;
    bool m_holdsGame = false;
    QStringList m_kept;
    QString m_suggestion;
    QString m_suggestionPath;
    bool m_found = false;
    QString m_foundFolder;
    QString m_foundVersion;
    bool m_foundLogin = false;
    bool m_moving = false;
    MoveStage m_moveStage = MoveStage::Preparing;
    double m_moveDone = 0;
    double m_moveTotal = 0;
    bool m_moveCopies = false;
    bool m_moveAllowed = false;
    QString m_failure;
    QString m_failureDetail;
    bool m_moved = false;
    QString m_movedNote;
    QStringList m_movedKept;
    QString m_movedFrom;
    Pending m_pending;
    bool m_missing = false;
    QString m_missingDetail;
};

} // namespace tavern::app
