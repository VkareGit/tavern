#pragma once

// The Backend that does the work (task 63, with tasks 36 and 37): it calls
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
//
// Threads. The window's thread never waits on the network or the disk:
//  - the engine thread runs one long job at a time (the status check, an
//    install, a verify, the checks before a start). The engine blocks and
//    spins local event loops (installer.h), so a job is a slot that runs to
//    its end; cancelling posts an event to that thread, which the job's own
//    event loops deliver to its CancelToken, so it stops the way Ctrl+C
//    stops `tavern install`. Progress comes back as queued calls, at most
//    five a second.
//  - the file thread does the small things in order: the settings file
//    (read at start, every write after), removing the token on logout, and
//    every two seconds a look at the lock and the token, so a game started
//    by another Tavern and a login saved elsewhere show up.
//  - the game process itself is watched from the window's thread
//    (GameProcess is asynchronous); it holds the game directory's lock,
//    taken by the engine thread before the checks, from the start to the
//    end of the game.
//
// Play (task 36): with "Update before playing" on, the patch service is
// asked first with short timeouts; a newer build (or another region or
// language than installed) is installed before the start, and the start
// follows when the install ends well. A failed check is not an error: the
// game starts as it is, so no network never keeps an installed game from
// starting. With the setting off nothing is asked.
//
// Starting (task 37): the command prefix, the environment lines, graphics
// quality, frame rate limit and vsync come from the settings (launchspec.h,
// src/game/gameoptions.h).
//
// Quitting Tavern does not stop a running game: the lock is left in place
// with the game's process recorded (InstallLock::leaveForGame), so the
// folder stays protected until the game ends, and the next Tavern shows the
// game as running and can stop it. An install, verify or check that runs
// when the backend is destroyed is cancelled and waited for.

#include "backend.h"
#include "gameprocess.h"
#include "installlock.h"
#include "launchspec.h"
#include "loginprovider.h"
#include "request.h"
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
#include <functional>
#include <memory>
#include <optional>

namespace tavern {
class CancelToken;
namespace install {
struct GameStatusReport;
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
        // Where the game's environment starts from.
        QProcessEnvironment session = QProcessEnvironment::systemEnvironment();
        qint64 earlyExitMs = launch::earlyExitMs;
        std::chrono::milliseconds stopGrace{10000};
        int pollMs = 2000;
        // The login (loginprovider.h); null: the placeholder.
        std::unique_ptr<LoginProvider> login;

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

private:
    struct EngineSetup;
    struct Prepared;

    EngineSetup setup() const;
    void postEngine(std::function<void(const CancelToken &)> work);
    void postFile(std::function<void()> work);
    void cancelEngine();
    template <typename F> void toWindow(F &&f);

    void settingsRead(const SettingsFile &file);
    void startStatus(bool online, bool forPlay);
    void applyStatus(const install::GameStatusReport &report, bool online);
    bool updateDue(const install::GameStatusReport &report) const;
    void playChecked(const install::GameStatusReport &report);
    void runInstall(bool thenPlay);
    void installEnded(bool ok, bool cancelled, ErrorKind kind, const QString &message, bool thenPlay);
    void startLaunchPrep();
    void launchPrepared(const std::shared_ptr<Prepared> &prepared);
    void gameEnded(const launch::ExitReport &report);
    void poll();
    void pollAnswered(bool tokenPresent, const std::optional<launch::LockHolder> &holder);
    void loginFinished(const LoginOutcome &outcome);
    std::optional<game::GameProfile> profile() const;

    Options m_options;
    QString m_settingsPath;
    Locations m_locations;
    QJsonObject m_settingsRaw;
    bool m_settingsLoaded = false;
    // The newest build the patch service named (or the install brought).
    std::optional<VersionRecord> m_available;
    bool m_started = false;

    QThread m_engineThread;
    QThread m_fileThread;
    QObject *m_engineContext = nullptr;
    QObject *m_fileContext = nullptr;
    std::atomic<int> m_engineJobs{0};
    std::atomic<int> m_fileJobs{0};
    // The id of the job that may be cancelled, and, on the engine thread
    // only, the token of the job running there.
    std::atomic<quint64> m_jobId{0};
    std::atomic<quint64> m_cancelledJob{0};
    quint64 m_runningJob = 0;
    CancelToken *m_runningToken = nullptr;

    // The game: our own process, or one another Tavern started (found
    // through the lock's record).
    std::unique_ptr<launch::GameProcess> m_process;
    std::shared_ptr<launch::InstallLock> m_lock;
    qint64 m_foreignGamePid = 0;
    QTimer m_foreignKill;
    bool m_stopRequested = false;
    bool m_playPending = false;
    std::optional<launch::LaunchSpec> m_lastLaunch;
    QStringList m_lastOptionsChanged;

    QTimer m_poll;
    bool m_pollInFlight = false;
    std::unique_ptr<LoginProvider> m_login;
};

} // namespace tavern::app
