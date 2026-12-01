// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the window knows of updating Tavern itself to a newer release, and
// the requests it makes (src/selfupdate/updater.h does the work):
//
//  - mode: what an update does here, from how this Tavern is installed
//    (thistavern.h): Replace for the installed copy (also when a file runs
//    while a copy is installed), Beside for a file run without installing
//    (the new file goes next to it, which stays), Package for a system
//    package (the button opens the release page: the package manager
//    installs the new one), None for a build of the sources (no button);
//  - while it runs: which step, how many bytes of how many, how fast, and
//    whether it can still be cancelled (not once the new Tavern installs
//    itself);
//  - at the end: Done (the window then restarts into the new Tavern),
//    Failed with a kind for the plain sentence and the engine's detail for
//    "Show details", or Cancelled; the running Tavern is untouched by the
//    last two;
//  - blockedBy: the game runs, or the game is being installed or checked:
//    the update waits for it, and while the update runs the game's own
//    actions wait (backend.h allows), so the two never run at once.
//
// The backend owns one, connects it to the engine (RealBackend) or to a
// script (FakeBackend), and reports through the functions below.
//
// Written from no outside source: the states are the project's own design.

#include <QObject>
#include <QString>

#include <functional>

namespace tavern::app {

class TavernUpdate : public QObject {
    Q_OBJECT
    Q_PROPERTY(Mode mode READ mode NOTIFY changed)
    Q_PROPERTY(Stage stage READ stage NOTIFY changed)
    Q_PROPERTY(Step step READ step NOTIFY changed)
    Q_PROPERTY(BlockedBy blockedBy READ blockedBy NOTIFY changed)
    // The version being put in place (the offered one, once started).
    Q_PROPERTY(QString version READ version NOTIFY changed)
    // Beside: the folder of the running file, as a person reads it.
    Q_PROPERTY(QString besideFolder READ besideFolder NOTIFY changed)
    Q_PROPERTY(double bytesDone READ bytesDone NOTIFY progressChanged)
    Q_PROPERTY(double bytesTotal READ bytesTotal NOTIFY progressChanged)
    Q_PROPERTY(double bytesPerSecond READ bytesPerSecond NOTIFY progressChanged)
    // A failure's kind (updater.h Outcome::kind) and the engine's words.
    Q_PROPERTY(QString failureKind READ failureKind NOTIFY changed)
    Q_PROPERTY(QString failureDetail READ failureDetail NOTIFY changed)
    Q_PROPERTY(bool canCancel READ canCancel NOTIFY changed)

public:
    enum class Mode { None, Replace, Beside, Package };
    Q_ENUM(Mode)
    enum class Stage { Idle, Working, Done, Failed, Cancelled };
    Q_ENUM(Stage)
    enum class Step { Checking, Downloading, Verifying, Installing, Restarting };
    Q_ENUM(Step)
    enum class BlockedBy { Nothing, Game, GameInstall };
    Q_ENUM(BlockedBy)

    explicit TavernUpdate(QObject *parent = nullptr);

    Mode mode() const { return m_mode; }
    Stage stage() const { return m_stage; }
    Step step() const { return m_step; }
    BlockedBy blockedBy() const { return m_blockedBy; }
    QString version() const { return m_version; }
    QString besideFolder() const { return m_besideFolder; }
    double bytesDone() const { return m_done; }
    double bytesTotal() const { return m_total; }
    double bytesPerSecond() const { return m_speed; }
    QString failureKind() const { return m_failureKind; }
    QString failureDetail() const { return m_failureDetail; }
    bool canCancel() const { return m_stage == Stage::Working && m_step != Step::Installing && m_step != Step::Restarting; }
    // Working, or done and about to restart: the game's actions wait.
    bool working() const { return m_stage == Stage::Working || m_stage == Stage::Done; }

    // The window's requests. start(): only with a version offered, a mode
    // that updates in place (Replace, Beside) and nothing blocking.
    Q_INVOKABLE void start();
    Q_INVOKABLE void cancel();
    // Leaves a failed or cancelled state.
    Q_INVOKABLE void dismiss();

    // The backend's side.
    void setOffered(const QString &version);
    void setMode(Mode mode, const QString &besideFolder);
    void setBlockedBy(BlockedBy blockedBy);
    void setWorker(std::function<void()> start, std::function<void()> cancel)
    {
        m_startWork = std::move(start);
        m_cancelWork = std::move(cancel);
    }
    void setStep(Step step);
    void setProgress(double done, double total, double speed);
    // The end: ok (then Restarting follows), cancelled, or failed with a
    // kind and the engine's detail.
    void finished(Stage stage, const QString &kind = {}, const QString &detail = {});
    // For the scripts: the whole state at once.
    void setState(Stage stage, Step step, const QString &version, const QString &kind, const QString &detail);

signals:
    void changed();
    void progressChanged();
    // An update that installed the new Tavern: the backend restarts into it.
    void restartWanted();

private:
    Mode m_mode = Mode::None;
    Stage m_stage = Stage::Idle;
    Step m_step = Step::Checking;
    BlockedBy m_blockedBy = BlockedBy::Nothing;
    QString m_offered;
    QString m_version;
    QString m_besideFolder;
    double m_done = 0;
    double m_total = 0;
    double m_speed = 0;
    QString m_failureKind;
    QString m_failureDetail;
    std::function<void()> m_startWork;
    std::function<void()> m_cancelWork;
};

} // namespace tavern::app
