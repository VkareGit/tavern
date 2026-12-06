// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The seam between the window and the engine (the engine does all
// the work, the window only shows its state and asks it to act).
//
// Backend holds what the window shows and decides which actions make sense
// in that state; a subclass connects it to whatever does the work:
// RealBackend runs the engine's functions (install, verify, status,
// launch), FakeBackend plays a script for the tests and screenshots.
//
// Assumptions about the engine, to be checked when the real backend is
// written; each is the smallest thing the window needs:
//  - It can tell, without the network, whether a game is installed and which
//    version (the installer's state file), and later whether the
//    servers publish a newer one. Until it knows, the state is Unknown.
//  - Install and update are one command that brings the install to the
//    newest version; it reports bytes and files done and total, and a speed.
//    Totals may be 0 while it is still planning.
//  - Verify reports the same kind of progress and ends Installed (repaired)
//    or with a Damaged error; while it checks the files the progress counts
//    files (and bytes while it reads them), its stage says which.
//  - Cancelling an install or a verify is safe at any moment and leaves the
//    previous install as it was (the installer's transaction), so the window may
//    cancel without asking.
//  - Login happens in a window of its own; the backend only says
//    LoggingIn until it ends, and can cancel it.
//  - The game's start and end are observable: Starting until its
//    process is up, Running while it is, Stopping after a stop request.
//  - A failure arrives as one of the ErrorKinds with a message in English
//    naming what failed (a host, a path, a version). The kind decides what
//    the window advises; the message is shown as it is.
//  - Settings are read when the backend starts: the backend calls
//    settings()->load() with what it read, the 15 game locales and, when the
//    file exists but cannot be read, why. Every accepted change is written
//    through writeSettings(), which must replace the file atomically and
//    may finish later (settingsWritten()).
//
// RealBackend (realbackend.h) is the subclass that does the work, through
// the same functions the commands call; FakeBackend plays scripts.
//  - The Tavern folder is known when the backend starts, or chosen
//    on the first run before anything else; until then, and while it is
//    being moved, no action is allowed (the window shows the first-run page
//    or the move's progress). A move is allowed only while nothing else
//    runs.
//  - Destroying the backend stops any running install or verify the safe way
//    (as cancel does); whether the game outlives Tavern is the real
//    backend's decision, the window only asks before quitting.

#include "folderstate.h"
#include "settings.h"
#include "thistavern.h"
#include "tavernupdate.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QtGlobal>

namespace tavern::app {

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(InstallState installState READ installState NOTIFY stateChanged)
    Q_PROPERTY(LoginState loginState READ loginState NOTIFY stateChanged)
    Q_PROPERTY(GameState gameState READ gameState NOTIFY stateChanged)
    Q_PROPERTY(QString installedVersion READ installedVersion NOTIFY stateChanged)
    Q_PROPERTY(QString availableVersion READ availableVersion NOTIFY stateChanged)
    Q_PROPERTY(Action primaryAction READ primaryAction NOTIFY stateChanged)
    Q_PROPERTY(QList<int> allowedActions READ allowedActions NOTIFY stateChanged)
    Q_PROPERTY(bool quitNeedsConfirmation READ quitNeedsConfirmation NOTIFY stateChanged)
    // Battle.net did not accept the saved login when the game last started
    // (src/game/loginlog.h): the next step is to log in again (primaryAction
    // LogIn), and Play stays allowed, so a false alarm never keeps anyone
    // from the game. False again once the saved login changes.
    Q_PROPERTY(bool loginRefused READ loginRefused NOTIFY stateChanged)

    // Progress of the running install, update or verify. Doubles, because QML
    // numbers are doubles and 2^53 bytes is far beyond any game.
    Q_PROPERTY(double bytesDone READ bytesDone NOTIFY progressChanged)
    Q_PROPERTY(double bytesTotal READ bytesTotal NOTIFY progressChanged)
    Q_PROPERTY(double filesDone READ filesDone NOTIFY progressChanged)
    Q_PROPERTY(double filesTotal READ filesTotal NOTIFY progressChanged)
    Q_PROPERTY(double bytesPerSecond READ bytesPerSecond NOTIFY progressChanged)
    // 0 to 1, or -1 while the totals are not known yet.
    Q_PROPERTY(double fraction READ fraction NOTIFY progressChanged)
    // Whole seconds at the current speed, or -1 when there is no speed.
    Q_PROPERTY(double secondsLeft READ secondsLeft NOTIFY progressChanged)
    // What the progress counts: a download, or a check of the
    // files, first by size and time (files only), then by their bytes.
    Q_PROPERTY(ProgressStage progressStage READ progressStage NOTIFY progressChanged)

    Q_PROPERTY(ErrorKind errorKind READ errorKind NOTIFY errorChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorChanged)

    Q_PROPERTY(tavern::app::Settings *settings READ settings CONSTANT)
    // The Tavern folder: the first-run page and the settings
    // page's "Game folder" section. While no folder is chosen, or while it
    // moves, no action is allowed.
    Q_PROPERTY(tavern::app::FolderState *folder READ folder CONSTANT)

    // The login seam. loginAvailable is false while Tavern has no
    // way to log in (the placeholder); the window then explains instead of
    // pretending a login failed. loginComponent is the QML item the window
    // loads into its login slot while the state is LoggingIn (empty: none),
    // with loginController as its "controller" property.
    Q_PROPERTY(bool loginAvailable READ loginAvailable NOTIFY stateChanged)
    Q_PROPERTY(QUrl loginComponent READ loginComponent NOTIFY stateChanged)
    Q_PROPERTY(QObject *loginController READ loginController NOTIFY stateChanged)

    // Whether the settings can reach the game: false when the game's
    // options key for it is not known (src/game/gameoptions.h).
    Q_PROPERTY(bool frameRateLimitSupported READ frameRateLimitSupported CONSTANT)
    Q_PROPERTY(bool vsyncSupported READ vsyncSupported CONSTANT)
    // Tavern's own version, for the About block.
    Q_PROPERTY(QString tavernVersion READ tavernVersion CONSTANT)
    // A newer Tavern (src/releasecheck). tavernReleaseChecks: whether this
    // Tavern looks for one at all: when it runs from an AppImage or is a
    // system package (which then says to install the new package), not
    // when it was built from the sources.
    // newerTavernVersion: the version to offer, "" when there is none, the
    // setting is off (unless the check by hand below found it), or "Not
    // now" was pressed for it.
    Q_PROPERTY(bool tavernReleaseChecks READ tavernReleaseChecks NOTIFY tavernReleaseChanged)
    Q_PROPERTY(QString newerTavernVersion READ newerTavernVersion NOTIFY tavernReleaseChanged)
    // The check by hand, Settings > About's "Check for Tavern updates"
    // (src/releasecheck, ReleaseWatch::checkByHand): Idle before the
    // first, Asking while it waits for its answer (the button waits too),
    // then what it found; tavernCheckVersion is the version that is out
    // when it is Newer. An answer given again within a minute of the last
    // check (nothing asked) looks the same.
    Q_PROPERTY(TavernCheck tavernCheck READ tavernCheck NOTIFY tavernCheckChanged)
    Q_PROPERTY(QString tavernCheckVersion READ tavernCheckVersion NOTIFY tavernCheckChanged)
    // The detailed network log switch (src/game/gamelogs.h): Unknown until
    // the game's home has been looked at (and with no Tavern folder), then
    // Off, On, or Foreign: the game has a logging setup of its own, which
    // Tavern leaves alone (the switch cannot be used then).
    Q_PROPERTY(NetLog netLog READ netLog NOTIFY gameLogsChanged)
    // Where Tavern keeps the logs of each game; empty while unknown. The
    // shown form starts with ~ for the home folder.
    Q_PROPERTY(QString logsFolder READ logsFolder NOTIFY gameLogsChanged)
    Q_PROPERTY(QString logsFolderShown READ logsFolderShown NOTIFY gameLogsChanged)
    // Whether setNetLog() would do anything now.
    Q_PROPERTY(bool netLogChangeable READ netLogChangeable NOTIFY gameLogsChanged)
    // How this Tavern is installed, and installing it from its AppImage or
    // removing it again (thistavern.h).
    Q_PROPERTY(tavern::app::ThisTavern *thisTavern READ thisTavern CONSTANT)
    // Updating this Tavern to the newer one (tavernupdate.h): its mode
    // follows thisTavern, the offered version newerTavernVersion; while it
    // runs, the game's actions wait.
    Q_PROPERTY(tavern::app::TavernUpdate *tavernUpdate READ tavernUpdate CONSTANT)

public:
    enum class InstallState { Unknown, NotInstalled, Installing, Installed, UpdateAvailable, Verifying };
    Q_ENUM(InstallState)
    enum class LoginState { LoggedOut, LoggingIn, LoggedIn };
    Q_ENUM(LoginState)
    enum class GameState { Stopped, Starting, Running, Stopping };
    Q_ENUM(GameState)

    // What went wrong, by what the user can do about it; the engine's own
    // error kinds (Malformed, Mismatch, Io, ...) map onto these.
    enum class ErrorKind {
        NoError,
        Network,     // a server could not be reached or kept failing
        DiskFull,    // not enough free space for the install
        FileAccess,  // a file or folder could not be read or written
        Damaged,     // game files do not match Blizzard's checksums
        Login,       // Battle.net refused or the login expired
        Launch,      // the game did not start or ended at once
        Unsupported, // the servers publish something this Tavern cannot install
        Internal,    // anything else; a bug in Tavern
        Busy,        // another Tavern installs, repairs or runs the game from the folder
    };
    Q_ENUM(ErrorKind)

    // Install and Update both run the same engine command; they are separate
    // so the window can say which one it is about to do.
    enum class Action { None, LogIn, Install, Update, Play, Stop, Cancel, Verify, LogOut };
    Q_ENUM(Action)
    enum class ProgressStage { Transfer, Checking, Hashing };
    Q_ENUM(ProgressStage)
    enum class TavernCheck { Idle, Asking, Newer, Newest, Failed };
    Q_ENUM(TavernCheck)
    enum class NetLog { Unknown, Off, On, Foreign };
    Q_ENUM(NetLog)

    struct Progress {
        qint64 bytesDone = 0;
        qint64 bytesTotal = 0;
        qint64 filesDone = 0;
        qint64 filesTotal = 0;
        qint64 bytesPerSecond = 0;
        ProgressStage stage = ProgressStage::Transfer;
        bool operator==(const Progress &) const = default;
    };

    explicit Backend(QObject *parent = nullptr);
    ~Backend() override;

    InstallState installState() const { return m_install; }
    LoginState loginState() const { return m_login; }
    GameState gameState() const { return m_game; }
    QString installedVersion() const { return m_installedVersion; }
    QString availableVersion() const { return m_availableVersion; }
    Progress progress() const { return m_progress; }
    double bytesDone() const { return double(m_progress.bytesDone); }
    double bytesTotal() const { return double(m_progress.bytesTotal); }
    double filesDone() const { return double(m_progress.filesDone); }
    double filesTotal() const { return double(m_progress.filesTotal); }
    double bytesPerSecond() const { return double(m_progress.bytesPerSecond); }
    ProgressStage progressStage() const { return m_progress.stage; }
    double fraction() const;
    double secondsLeft() const;
    ErrorKind errorKind() const { return m_errorKind; }
    QString errorMessage() const { return m_errorMessage; }
    Settings *settings() const { return m_settings; }
    FolderState *folder() const { return m_folder; }
    ThisTavern *thisTavern() const { return m_thisTavern; }
    TavernUpdate *tavernUpdate() const { return m_tavernUpdate; }
    virtual QString tavernVersion() const = 0;
    virtual bool loginAvailable() const { return true; }
    virtual QUrl loginComponent() const { return {}; }
    virtual QObject *loginController() const { return nullptr; }
    virtual bool frameRateLimitSupported() const { return true; }
    virtual bool vsyncSupported() const { return true; }
    bool tavernReleaseChecks() const { return m_releaseChecks; }
    QString newerTavernVersion() const;
    TavernCheck tavernCheck() const { return m_tavernCheck; }
    bool loginRefused() const { return m_loginRefused; }
    NetLog netLog() const { return m_netLog; }
    QString logsFolder() const { return m_logsFolder; }
    QString logsFolderShown() const { return m_logsFolderShown.isEmpty() ? m_logsFolder : m_logsFolderShown; }
    QString tavernCheckVersion() const { return m_tavernCheckVersion; }
    // The newer version's release page; empty when none is offered.
    QUrl newerTavernPage() const;

    // The one next step towards playing in the current state.
    Action primaryAction() const;
    bool allows(Action action) const;
    QList<int> allowedActions() const;
    bool quitNeedsConfirmation() const;

    // The only way the window acts. An action the state does not allow is
    // ignored and returns false, so a stale key press cannot start a second
    // install or log out under a running game. Starting an action clears the
    // last error, which belonged to the previous attempt.
    Q_INVOKABLE bool run(tavern::app::Backend::Action action);
    Q_INVOKABLE void dismissError();
    // The newer Tavern's release page, in the system's browser.
    Q_INVOKABLE void openTavernRelease();
    // Where a newer Tavern is to be had, when this one cannot install the
    // game's version: the offered newer release's page, or else the
    // project's latest release (releasesPage()), in the system's browser.
    Q_INVOKABLE void openTavernReleases();
    // "Not now": the offered version is not offered again; a newer one is.
    Q_INVOKABLE void dismissTavernRelease();
    // "Check for Tavern updates": asks now whether a newer Tavern is out.
    // Ignored while a check by hand runs, and by a Tavern that does not
    // look for new versions (tavernReleaseChecks).
    Q_INVOKABLE void checkTavernNow();
    // Battle.net's shop for Hearthstone, in the system's browser: the shop
    // inside the game stays closed under Tavern (stubs/behaviour.toml says
    // why), so this is where a purchase is made instead.
    Q_INVOKABLE void openShop();
    static QUrl shopPage();
    QUrl releasesPage() const;
    // The detailed network log on or off; ignored while the switch cannot
    // be used (no folder, a move, the game's own setup, not looked at yet).
    Q_INVOKABLE void setNetLog(bool on);
    bool netLogChangeable() const;
    // The folder of the logs, in the system's file manager.
    Q_INVOKABLE void openLogsFolder();

signals:
    void stateChanged();
    void progressChanged();
    void errorChanged();
    void tavernReleaseChanged();
    void tavernCheckChanged();
    void gameLogsChanged();

protected:
    // The work itself, called only by run() and only when allows() said yes.
    virtual void startInstall() = 0;
    virtual void startVerify() = 0;
    virtual void cancelInstall() = 0;
    virtual void logIn() = 0;
    virtual void cancelLogIn() = 0;
    virtual void logOut() = 0;
    virtual void play() = 0;
    virtual void stop() = 0;
    // Starts writing the settings; the subclass calls settingsWritten()
    // with the result, at once or later.
    virtual void writeSettings(const SettingsValues &values) = 0;
    // An empty string, or why the write failed (in English, naming the
    // file). One call per writeSettings(), in the same order.
    void settingsWritten(const QString &error);

    // The Tavern folder's requests (folderstate.h), called only when the
    // state allows them; the subclass reports back through folder().
    virtual void checkFolder(const QString &path, FolderState::Purpose purpose);
    virtual void chooseFolder(const QString &path);
    virtual void keepEarlierInstall();
    virtual void moveFolder(const QString &path);
    virtual void cancelFolderMove();
    virtual void forgetFolderMove();
    virtual void findMissingFolder(const QString &path);
    virtual void replaceMissingFolder(const QString &path);

    // What the subclass reports. Each emits only on a real change.
    void setInstallState(InstallState state);
    void setLoginState(LoginState state);
    void setGameState(GameState state);
    void setVersions(const QString &installed, const QString &available);
    void setProgress(const Progress &progress);
    void reportError(ErrorKind kind, const QString &message);
    // What the subclass knows of a newer Tavern: whether it looks at all,
    // and the version to offer with its page (empty: none).
    void setTavernRelease(bool checks, const QString &version, const QUrl &page);
    // Opens an address in the system's browser.
    virtual void openAddress(const QUrl &url) = 0;
    // "Not now" was pressed for `version`; the subclass remembers it.
    virtual void tavernReleaseDismissed(const QString &version) = 0;
    // The check by hand, called only by checkTavernNow(); the subclass
    // reports through setTavernCheck(): Asking while it waits, then the
    // answer (at once when no request is needed).
    virtual void startTavernCheck() = 0;
    void setTavernCheck(TavernCheck state, const QString &version = {});
    // The game's logs: the subclass switches the log (and reports the state
    // after it through setGameLogs()) and opens the folder.
    virtual void changeNetLog(bool on);
    virtual void showLogsFolder();
    void setLoginRefused(bool refused);
    void setGameLogs(NetLog state, const QString &folder, const QString &shown = {});

private:
    bool installBusy() const;
    void updateMoveAllowed();
    void followTavernUpdate();

    InstallState m_install = InstallState::Unknown;
    LoginState m_login = LoginState::LoggedOut;
    GameState m_game = GameState::Stopped;
    QString m_installedVersion;
    QString m_availableVersion;
    Progress m_progress;
    ErrorKind m_errorKind = ErrorKind::NoError;
    QString m_errorMessage;
    Settings *m_settings = nullptr;
    FolderState *m_folder = nullptr;
    ThisTavern *m_thisTavern = nullptr;
    TavernUpdate *m_tavernUpdate = nullptr;
    bool m_folderBlocked = false;
    bool m_releaseChecks = false;
    QString m_newerVersion;
    QUrl m_newerPage;
    TavernCheck m_tavernCheck = TavernCheck::Idle;
    QString m_tavernCheckVersion;
    bool m_loginRefused = false;
    NetLog m_netLog = NetLog::Unknown;
    QString m_logsFolder;
    QString m_logsFolderShown;
};

} // namespace tavern::app
