// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Backend that does the work: it calls
// the same functions the commands call, in this process, and turns their
// progress and results into the window's state.
//
//   window action      engine function (and the command that calls it)
//   start, Play        install::checkGameStatus     (tavern status)
//   Install, Update    install::installGame         (tavern install)
//   Check files        install::verifyGame          (tavern verify)
//   Play               launch::InstallLock, checkLaunchable, buildLaunchSpec,
//                      prepareGame, GameProcess     (tavern launch)
//   Log out            game::removeTokenFile
//   game ended         launch::afterGame: the login's verdict, a copy
//                      of Player.log (tavern launch)
//   Detailed network   game::setNetLog, readNetLog (tavern net-log)
//   log
//   first run, folder  locations::resolve, checkFolder, chooseFolder,
//                      moveFolder        (tavern folder)
//   Check for Tavern   releasecheck::ReleaseWatch::checkByHand
//   updates                              (tavern self-check)
//
// Threads. The window's thread never waits on the network or the disk:
//  - the engine thread runs one long job at a time (the status check, an
//    install, a verify, the checks before a start). The engine blocks and
//    spins local event loops (installer.h), and such a loop also delivers
//    the next job's queued call; so jobs wait in a queue of their own and a
//    job never starts inside another one's loop (an install that
//    ran inside the start-up check's wait for the patch service was undone
//    by that check's late answer). Cancelling posts an event to that
//    thread, which the job's own event loops deliver to its CancelToken, so
//    it stops the way Ctrl+C stops `tavern install`. Progress comes back as
//    queued calls, at most five a second.
//  - the file thread does the small things in order: the settings file
//    (read at start, every write after), removing the token on logout, and
//    every two seconds a look at the lock and the token, so a game started
//    by another Tavern and a login saved elsewhere show up.
//  - the game process itself is watched from the window's thread
//    (GameProcess is asynchronous); it holds the game directory's lock,
//    taken by the engine thread before the checks, from the start to the
//    end of the game.
//
// What the window shows comes from two kinds of answers. What is on the
// disk (the install state, the token, the lock) is the truth and is read
// again after every operation; each reading is numbered when it is taken,
// and one taken before a reading the window already shows is dropped, so an
// answer that arrives late never puts an older state back. What the patch
// service says (the newest build) is advice: it is numbered the same way,
// kept only if it is for the region and language set now, and the
// start-up check that asks for it is the one job that gives way: an
// operation the user starts cancels it (its request and retry timer end at
// once) and it is asked again after that operation.
//
// Play: with "Update before playing" on, the patch service is
// asked first with short timeouts; a newer build (or another region or
// language than installed) is installed before the start, and the start
// follows when the install ends well. A failed check is not an error: the
// game starts as it is, so no network never keeps an installed game from
// starting. With the setting off nothing is asked.
//
// Starting: the command prefix, the environment lines, graphics
// quality, frame rate limit and vsync come from the settings (launchspec.h,
// src/game/gameoptions.h).
//
// The Tavern folder: the places come from src/locations/resolver.h
// when the settings are read (an interrupted move is put right there, on
// the file thread). With no folder chosen the window shows its first-run
// page and nothing else starts: no status check, no poll, until a folder is
// chosen or an earlier install is kept. Checking a folder runs on the file
// thread; choosing one, keeping an earlier install and a move run on the
// engine thread as operations (a move can take minutes across disks). Its
// copy is synchronous and spins no event loop, so Cancel and closing the
// window also set a stop flag the copy reads between chunks of every file,
// so one large file does not hold a cancel up. A window started with --folder shows that folder for
// the run and moves nothing; a move is bound to the folder shown.
// The window follows a folder another Tavern moved: the poll reads the
// settings, and an install or a start first takes the game directory's
// lock of the places the settings name now (a move holds the same lock),
// so no operation recreates the old folder empty.
//
// Quitting Tavern does not stop a running game: the lock is left in place
// with the game's process recorded (InstallLock::leaveForGame), so the
// folder stays protected until the game ends, and the next Tavern shows the
// game as running and can stop it. An install, verify or check that runs
// when the backend is destroyed is cancelled and waited for; every request
// it has made ends at once (the version check, and the install's and
// verify's metadata requests, queued ones and retry timers included: their
// NetworkSource carries the job's cancel token), so the
// wait is not one for network timeouts.
//
// Stop for a game another Tavern started is bound to that one process
// (processref.h): SIGTERM and the SIGKILL after the grace period
// go through a reference taken when Stop is asked, and a lock that names
// another game meanwhile cancels the pending SIGKILL.

#include "backend.h"
#include "gameprocess.h"
#include "installlock.h"
#include "installstate.h"
#include "launchspec.h"
#include "loginprovider.h"
#include "releasewatch.h"
#include "selfinstall.h"
#include "updater.h"
#include "request.h"
#include "resolver.h"
#include "settingsfile.h"
#include "versionservice.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QProcessEnvironment>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace tavern {
class CancelToken;
struct Error;
namespace install {
struct GameStatusReport;
struct StatusSettings;
}
namespace launch {
class ProcessRef;
}
} // namespace tavern

namespace tavern::app {

class RealBackend final : public Backend {
    Q_OBJECT

public:
    struct Options {
        // Empty: defaultSettingsPath().
        QString settingsPath;
        // Each field given wins over the settings file and the default.
        Locations locations;
        // --folder: this Tavern folder for this run (not saved).
        QString folder;
        // Testing aids, as the install command's --patch-url, --cdn-url and
        // --unity-api: a local server instead of Blizzard's and Unity's.
        QList<QUrl> patchService;
        QList<QUrl> cdnMirrors;
        QUrl unityApi;
        bool unityAllowHttp = false;
        // The download settings of installs; nullopt: the engine's, with 8
        // downloads at once as `tavern install`.
        std::optional<net::Settings> network;
        // The version checks: short, so a dead network costs seconds.
        net::Settings checkNetwork = quickCheck();
        // Tavern's record of whether the game took the saved login
        // (src/game/loginlog.h); empty: game::defaultLoginRecordPath().
        QString loginRecord;
        // Where the game's environment starts from.
        QProcessEnvironment session = QProcessEnvironment::systemEnvironment();
        qint64 earlyExitMs = launch::earlyExitMs;
        std::chrono::milliseconds stopGrace{10000};
        int pollMs = 2000;
        // The login (loginprovider.h); null: the placeholder.
        std::unique_ptr<LoginProvider> login;
        // Whether to look for a newer Tavern: true for one that runs from
        // an AppImage or is a system package (the program decides,
        // src/cli/main.cpp); a build of the sources never asks. The look
        // starts once the settings are read, and only while their
        // tavernReleaseNotice is on.
        bool releaseChecks = false;
        releasecheck::ReleaseWatch::Options releaseWatch;
        // Whether the window offers to install this Tavern on the computer
        // from its AppImage, or to remove it (src/selfinstall): the program
        // turns it on; the tests leave it off or set the places.
        bool selfInstall = false;
        std::optional<selfinstall::Places> selfInstallPlaces;
        std::optional<selfinstall::Running> selfInstallRunning;
        // How long the first run waits, from begin(), for that answer before
        // it shows the folder choice anyway (ThisTavern::expectFacts). The
        // answer follows the settings and reads a few small files; a slow
        // disk or a busy file thread must still not keep anyone out.
        std::chrono::milliseconds selfInstallWait{2500};
        // Updating Tavern itself to the offered release (src/selfupdate):
        // the program turns it on with selfInstall; the tests point its
        // addresses at a local server and its work at a directory of their
        // own. When an update is done the window quits and `restart` starts
        // the new Tavern (by default detached, with this run's arguments).
        bool selfUpdate = false;
        std::optional<selfupdate::Origins> selfUpdateOrigins;
        QString selfUpdateWork;
        std::function<void(const QString &program)> restart;
        // How long "Restarting…" stays before the window quits.
        std::chrono::milliseconds restartDelay{1200};

        static net::Settings quickCheck();
    };

    explicit RealBackend(Options options, QObject *parent = nullptr);
    ~RealBackend() override;

    // Reads the settings, then what is installed, then asks for the newest
    // version. Call once, after the QML is loaded or before; nothing runs
    // until then.
    void begin();

    QString tavernVersion() const override;
    bool loginAvailable() const override;
    QUrl loginComponent() const override;
    QObject *loginController() const override;
    bool frameRateLimitSupported() const override;
    bool vsyncSupported() const override;

    // Where things are, once begin() has read the settings.
    const Locations &locations() const { return m_locations; }
    QString settingsPath() const { return m_settingsPath; }
    // No job on either thread and no game process: for tests and the
    // program's own shutdown.
    bool idle() const;
    // The game's process id while it runs (ours or one found running).
    qint64 gameProcessId() const;
    // What the last start wrote into the game's options file.
    QStringList lastOptionsChanged() const { return m_lastOptionsChanged; }
    // The last launch's description, for tests and the log.
    std::optional<launch::LaunchSpec> lastLaunch() const { return m_lastLaunch; }
    // The look for a newer Tavern; null when this one does not look, or
    // before the settings are read.
    releasecheck::ReleaseWatch *releaseWatch() const { return m_releaseWatch.get(); }

protected:
    void startInstall() override;
    void startVerify() override;
    void cancelInstall() override;
    void logIn() override;
    void cancelLogIn() override;
    void logOut() override;
    void play() override;
    void stop() override;
    void writeSettings(const SettingsValues &values) override;
    void checkFolder(const QString &path, FolderState::Purpose purpose) override;
    void chooseFolder(const QString &path) override;
    void keepEarlierInstall() override;
    void moveFolder(const QString &path) override;
    void cancelFolderMove() override;
    void forgetFolderMove() override;
    void findMissingFolder(const QString &path) override;
    void replaceMissingFolder(const QString &path) override;
    void openAddress(const QUrl &url) override;
    void tavernReleaseDismissed(const QString &version) override;
    void startTavernCheck() override;
    void changeNetLog(bool on) override;
    void showLogsFolder() override;

private:
    void startReleaseWatch();
    void showHandAnswer(const releasecheck::HandAnswer &answer);
    void startSelfInstall();
    void startSelfUpdate();

    struct EngineSetup;
    struct Prepared;
    struct VersionAnswer;
    // The start-up check gives way to an operation; everything else is an
    // operation (an install, a verify, the checks before a start, Play's
    // own version check).
    enum class JobKind : quint8 { Advisory, Operation };
    struct EngineJob {
        quint64 id = 0;
        JobKind kind = JobKind::Operation;
        std::function<void(const CancelToken &)> work;
    };

    static VersionAnswer askVersion(const install::StatusSettings &settings, const CancelToken &token);
    EngineSetup setup() const;
    void postEngine(std::function<void(const CancelToken &)> work, JobKind kind = JobKind::Operation);
    void runEngineJobs();
    void deliverCancel();
    void postFile(std::function<void()> work);
    void cancelEngine();
    template <typename F> void toWindow(F &&f);
    // A number for a reading of the disk or a question to the server,
    // taken just before it on whichever thread makes it.
    quint64 observe() { return ++m_observation; }

public:
    // What the resolver answered, carried between threads.
    struct Where;

private:
    locations::Overrides overrides() const;
    void settingsRead(const SettingsFile &file, const Where &where);
    void applyWhere(const Where &where);
    void runFolderJob(const QString &chosen, bool keepFound, const QString &moveTo, bool replace = false);
    void startStatus(bool online, bool forPlay);
    void applyDisk(const install::GameStatusReport &report, quint64 seen, bool operationEnded = false);
    void applyServer(const VersionAnswer &answer, quint64 asked, const QString &region, const QString &locale);
    void refreshInstallState(bool operationEnded);
    bool updateDue() const;
    void playChecked(const std::optional<Error> &versionError);
    void runInstall(bool thenPlay);
    void installEnded(bool ok, bool cancelled, ErrorKind kind, const QString &message, bool thenPlay);
    void startLaunchPrep();
    void launchPrepared(const std::shared_ptr<Prepared> &prepared);
    void gameEnded(const launch::ExitReport &report);
    void poll();
    void pollAnswered(bool tokenPresent, bool loginRefused, const std::optional<launch::LockHolder> &holder, quint64 seen);
    // The detailed network log's state in the game's home now, read on the
    // file thread.
    void readGameLogs();
    void gameLogsAnswered(int state, const QString &home, const QString &error);
    void forgetForeignGame();
    // The places the settings name now, when another Tavern moved the
    // folder since the window last looked.
    void followSettingsNow();
    void loginFinished(const LoginOutcome &outcome);
    std::optional<game::GameProfile> profile() const;

    Options m_options;
    QString m_settingsPath;
    QString m_loginRecord;
    Locations m_locations;
    QJsonObject m_settingsRaw;
    bool m_settingsLoaded = false;
    // Where everything is, from the resolver; the folder chosen.
    locations::Layout m_layout;
    locations::FoundInstall m_found;
    bool m_located = false;
    quint64 m_folderCheck = 0;
    bool m_started = false;
    bool m_closing = false;

    // What the disk said last (the install state, or why it cannot be
    // read), and the newest build the patch service named (or the install
    // brought), each with the number of the reading it came from.
    std::optional<install::InstallState> m_diskState;
    QString m_diskStateError;
    quint64 m_stateSeen = 0;
    quint64 m_tokenSeen = 0;
    quint64 m_lockSeen = 0;
    std::optional<VersionRecord> m_available;
    quint64 m_availableSeen = 0;
    std::atomic<quint64> m_observation{0};

    QThread m_engineThread;
    QThread m_fileThread;
    QObject *m_engineContext = nullptr;
    QObject *m_fileContext = nullptr;
    std::atomic<int> m_engineJobs{0};
    std::atomic<int> m_fileJobs{0};
    // The queue of engine jobs, posted from the window's thread and taken
    // on the engine thread.
    std::mutex m_engineMutex;
    std::deque<EngineJob> m_engineQueue;
    // Every job up to m_cancelledJob is to stop; advisory jobs up to
    // m_advisoryCancelled too.
    std::atomic<quint64> m_jobId{0};
    std::atomic<quint64> m_cancelledJob{0};
    std::atomic<quint64> m_advisoryCancelled{0};
    // On the engine thread only: the job running there.
    bool m_engineBusy = false;
    quint64 m_runningJob = 0;
    JobKind m_runningKind = JobKind::Operation;
    CancelToken *m_runningToken = nullptr;

    // The game: our own process, or one another Tavern started (found
    // through the lock's record), known by its number and start time.
    std::unique_ptr<launch::GameProcess> m_process;
    std::shared_ptr<launch::InstallLock> m_lock;
    qint64 m_foreignGamePid = 0;
    QString m_foreignGameStart;
    // The foreign game Stop was asked for, held until it ends, and the
    // SIGKILL due after the grace period, which goes to that one process.
    std::shared_ptr<launch::ProcessRef> m_foreignStop;
    QTimer m_foreignKill;
    bool m_stopRequested = false;
    std::optional<launch::LaunchSpec> m_lastLaunch;
    QStringList m_lastOptionsChanged;

    QTimer m_poll;
    bool m_pollInFlight = false;
    // The stop request of the folder job last started, set from this
    // thread and read by its copy on the engine thread.
    std::shared_ptr<std::atomic<bool>> m_folderStop;
    std::unique_ptr<LoginProvider> m_login;
    std::unique_ptr<releasecheck::ReleaseWatch> m_releaseWatch;
    // Tavern's own update while it runs, and the Tavern to start once the
    // window has closed after one.
    selfupdate::Updater *m_updater = nullptr;
    QString m_restartProgram;
};

} // namespace tavern::app
