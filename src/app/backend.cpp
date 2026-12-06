// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend.h"

#include "tavernrelease.h"

#include <algorithm>
#include <cmath>

namespace tavern::app {

Backend::Backend(QObject *parent)
    : QObject(parent),
      // The writer is only called after construction, when a change comes in,
      // so the virtual call reaches the subclass.
      m_settings(new Settings([this](const SettingsValues &values) { writeSettings(values); }, this)),
      m_folder(new FolderState(this)), m_thisTavern(new ThisTavern(this)), m_tavernUpdate(new TavernUpdate(this))
{
    followTavernUpdate();
    // Virtual calls, made only after construction.
    m_folder->setActions(FolderState::Actions{
        [this](const QString &path, FolderState::Purpose purpose) { checkFolder(path, purpose); },
        [this](const QString &path) { chooseFolder(path); },
        [this] { keepEarlierInstall(); },
        [this](const QString &path) {
            if (m_folder->moveAllowed())
                moveFolder(path);
        },
        [this] { cancelFolderMove(); },
        [this] { forgetFolderMove(); },
        [this](const QString &path) { findMissingFolder(path); },
        [this](const QString &path) { replaceMissingFolder(path); },
    });
    // The first run and a move decide which actions are allowed.
    connect(m_folder, &FolderState::changed, this, [this] {
        // A missing folder too: nothing is installed into a place that may
        // only be a disk not connected.
        const bool blocked = m_folder->firstRun() || m_folder->moving() || m_folder->missing();
        if (blocked != m_folderBlocked) {
            m_folderBlocked = blocked;
            emit stateChanged();
            emit gameLogsChanged();
        }
    });
    // The setting hides or shows the notice of a newer Tavern.
    connect(m_settings, &Settings::changed, this, [this, shown = true]() mutable {
        if (m_settings->tavernReleaseNotice() != shown) {
            shown = m_settings->tavernReleaseNotice();
            emit tavernReleaseChanged();
        }
    });
}

// The update of Tavern itself follows what the backend knows: its mode
// from how this Tavern is installed, the version from the offer, and what
// blocks it from the game's state; and its running blocks the game's
// actions (allows()).
void Backend::followTavernUpdate()
{
    const auto mode = [this] {
        const QString running = m_thisTavern->runningPath();
        const qsizetype slash = running.lastIndexOf(u'/');
        const QString folder = slash > 0 ? running.left(slash) : running;
        switch (m_thisTavern->kind()) {
        case ThisTavern::Kind::Package:
            return m_tavernUpdate->setMode(TavernUpdate::Mode::Package, {});
        case ThisTavern::Kind::Source:
            return m_tavernUpdate->setMode(TavernUpdate::Mode::None, {});
        case ThisTavern::Kind::InstalledCopy:
            return m_tavernUpdate->setMode(TavernUpdate::Mode::Replace, {});
        case ThisTavern::Kind::File:
            return m_thisTavern->installed() ? m_tavernUpdate->setMode(TavernUpdate::Mode::Replace, {})
                                             : m_tavernUpdate->setMode(TavernUpdate::Mode::Beside, folder);
        }
    };
    mode();
    connect(m_thisTavern, &ThisTavern::changed, this, mode);
    connect(this, &Backend::tavernReleaseChanged, this, [this] { m_tavernUpdate->setOffered(newerTavernVersion()); });
    connect(this, &Backend::stateChanged, this, [this] {
        m_tavernUpdate->setBlockedBy(m_game != GameState::Stopped ? TavernUpdate::BlockedBy::Game
                                     : installBusy()              ? TavernUpdate::BlockedBy::GameInstall
                                                                  : TavernUpdate::BlockedBy::Nothing);
    });
    connect(m_tavernUpdate, &TavernUpdate::changed, this, [this, working = false]() mutable {
        if (m_tavernUpdate->working() != working) {
            working = m_tavernUpdate->working();
            emit stateChanged();
        }
    });
}

QString Backend::newerTavernVersion() const
{
    const bool shown = m_settings->tavernReleaseNotice() || m_tavernCheck == TavernCheck::Newer;
    return m_releaseChecks && shown ? m_newerVersion : QString();
}

QUrl Backend::newerTavernPage() const
{
    return newerTavernVersion().isEmpty() ? QUrl() : m_newerPage;
}

void Backend::openTavernRelease()
{
    const QUrl page = newerTavernPage();
    if (page.isValid())
        openAddress(page);
}

// GitHub sends <project>/releases/latest to the newest release's page
// (https://docs.github.com/en/repositories/releasing-projects-on-github/linking-to-releases);
// the project's address is the one the release check uses.
QUrl Backend::releasesPage() const
{
    const QUrl newer = newerTavernPage();
    if (newer.isValid())
        return newer;
    QUrl page = releasecheck::builtInProject().page;
    page.setPath(page.path() + QStringLiteral("/releases/latest"));
    return page;
}

void Backend::openTavernReleases()
{
    openAddress(releasesPage());
}

// Blizzard's public shop page for Hearthstone, the address the game's own
// website links as its shop (https://hearthstone.blizzard.com/en-us, read
// 2026-11-30). It names no region or language: the shop picks them.
QUrl Backend::shopPage()
{
    return QUrl(QStringLiteral("https://shop.battle.net/family/hearthstone"));
}

void Backend::openShop()
{
    openAddress(shopPage());
}

void Backend::dismissTavernRelease()
{
    const QString version = newerTavernVersion();
    if (version.isEmpty())
        return;
    tavernReleaseDismissed(version);
}

void Backend::checkTavernNow()
{
    if (!m_releaseChecks || m_tavernCheck == TavernCheck::Asking)
        return;
    startTavernCheck();
}

void Backend::setTavernCheck(TavernCheck state, const QString &version)
{
    const QString shownVersion = state == TavernCheck::Newer ? version : QString();
    if (state == m_tavernCheck && shownVersion == m_tavernCheckVersion)
        return;
    const QString offeredBefore = newerTavernVersion();
    m_tavernCheck = state;
    m_tavernCheckVersion = shownVersion;
    emit tavernCheckChanged();
    // A newer version found by hand shows even with the setting off.
    if (newerTavernVersion() != offeredBefore)
        emit tavernReleaseChanged();
}

void Backend::setTavernRelease(bool checks, const QString &version, const QUrl &page)
{
    if (checks == m_releaseChecks && version == m_newerVersion && page == m_newerPage)
        return;
    m_releaseChecks = checks;
    m_newerVersion = version;
    m_newerPage = page;
    emit tavernReleaseChanged();
}

bool Backend::netLogChangeable() const
{
    return !m_folderBlocked && (m_netLog == NetLog::Off || m_netLog == NetLog::On);
}

void Backend::setNetLog(bool on)
{
    if (!netLogChangeable() || (m_netLog == NetLog::On) == on)
        return;
    changeNetLog(on);
}

void Backend::openLogsFolder()
{
    if (m_logsFolder.isEmpty() || m_folderBlocked)
        return;
    showLogsFolder();
}

void Backend::changeNetLog(bool) {}
void Backend::showLogsFolder() {}

void Backend::setLoginRefused(bool refused)
{
    if (refused == m_loginRefused)
        return;
    m_loginRefused = refused;
    emit stateChanged();
}

void Backend::setGameLogs(NetLog state, const QString &folder, const QString &shown)
{
    if (state == m_netLog && folder == m_logsFolder && shown == m_logsFolderShown)
        return;
    m_netLog = state;
    m_logsFolder = folder;
    m_logsFolderShown = shown;
    emit gameLogsChanged();
}

void Backend::checkFolder(const QString &, FolderState::Purpose) {}
void Backend::chooseFolder(const QString &) {}
void Backend::keepEarlierInstall() {}
void Backend::moveFolder(const QString &) {}
void Backend::cancelFolderMove() {}
void Backend::forgetFolderMove() {}
void Backend::findMissingFolder(const QString &) {}
void Backend::replaceMissingFolder(const QString &) {}

void Backend::updateMoveAllowed()
{
    m_folder->setMoveAllowed(!installBusy() && m_game == GameState::Stopped && m_login != LoginState::LoggingIn
                             && m_install != InstallState::Unknown);
    // Removing Tavern (and perhaps the game) waits for the same quiet.
    m_thisTavern->setCanRemove(!installBusy() && m_game == GameState::Stopped && !m_folder->moving());
}

Backend::~Backend() = default;

double Backend::fraction() const
{
    // Bytes are the honest measure of a download; a verify of files already
    // on disk may only know how many files it has checked.
    if (m_progress.bytesTotal > 0)
        return std::clamp(double(m_progress.bytesDone) / double(m_progress.bytesTotal), 0.0, 1.0);
    if (m_progress.filesTotal > 0)
        return std::clamp(double(m_progress.filesDone) / double(m_progress.filesTotal), 0.0, 1.0);
    return -1;
}

double Backend::secondsLeft() const
{
    if (m_progress.bytesPerSecond <= 0 || m_progress.bytesTotal <= 0)
        return -1;
    const qint64 left = std::max<qint64>(0, m_progress.bytesTotal - m_progress.bytesDone);
    return std::ceil(double(left) / double(m_progress.bytesPerSecond));
}

bool Backend::installBusy() const
{
    return m_install == InstallState::Installing || m_install == InstallState::Verifying;
}

Backend::Action Backend::primaryAction() const
{
    if (m_folderBlocked)
        return Action::None;
    // A running game comes first: nothing else may touch its files.
    if (m_game == GameState::Starting || m_game == GameState::Running)
        return Action::Stop;
    if (m_game == GameState::Stopping)
        return Action::None;
    if (installBusy())
        return Action::Cancel;
    // Tavern updating itself, and restarting after it: nothing to press.
    if (m_tavernUpdate->working())
        return Action::None;
    // Downloading needs no login (Blizzard's CDN is public), so a missing or
    // old game is the first thing to fix, and the login can follow.
    switch (m_install) {
    case InstallState::Unknown:
        return Action::None;
    case InstallState::NotInstalled:
        return Action::Install;
    case InstallState::UpdateAvailable:
        return Action::Update;
    default:
        break;
    }
    switch (m_login) {
    case LoginState::LoggedOut:
        return Action::LogIn;
    case LoginState::LoggingIn:
        return Action::Cancel;
    case LoginState::LoggedIn:
        break;
    }
    // The game refused the saved login: logging in again comes first, and
    // Play stays beside it.
    return m_loginRefused ? Action::LogIn : Action::Play;
}

bool Backend::allows(Action action) const
{
    if (m_folderBlocked)
        return false;
    // Tavern updating itself: the game is neither installed, checked nor
    // started meanwhile.
    if (m_tavernUpdate->working() && (action == Action::Install || action == Action::Update || action == Action::Verify || action == Action::Play))
        return false;
    const bool stopped = m_game == GameState::Stopped;
    switch (action) {
    case Action::None:
        return false;
    case Action::Install:
        return stopped && m_install == InstallState::NotInstalled;
    case Action::Update:
        return stopped && m_install == InstallState::UpdateAvailable;
    case Action::Verify:
        return stopped && (m_install == InstallState::Installed || m_install == InstallState::UpdateAvailable);
    case Action::Cancel:
        return installBusy() || m_login == LoginState::LoggingIn;
    case Action::LogIn:
        return stopped && (m_login == LoginState::LoggedOut || (m_login == LoginState::LoggedIn && m_loginRefused));
    case Action::LogOut:
        return stopped && m_login == LoginState::LoggedIn;
    case Action::Play:
        return stopped && m_install == InstallState::Installed && m_login == LoginState::LoggedIn;
    case Action::Stop:
        return m_game == GameState::Starting || m_game == GameState::Running;
    }
    return false;
}

QList<int> Backend::allowedActions() const
{
    QList<int> actions;
    for (const Action action : {Action::LogIn, Action::Install, Action::Update, Action::Play, Action::Stop,
                                Action::Cancel, Action::Verify, Action::LogOut})
        if (allows(action))
            actions.append(int(action));
    return actions;
}

bool Backend::quitNeedsConfirmation() const
{
    return m_folder->moving() || installBusy() || m_game == GameState::Starting || m_game == GameState::Running;
}

bool Backend::run(Action action)
{
    if (!allows(action))
        return false;
    dismissError();
    switch (action) {
    case Action::Install:
    case Action::Update:
        startInstall();
        break;
    case Action::Verify:
        startVerify();
        break;
    case Action::Cancel:
        // An install and a login can run side by side; the install is the
        // one the window shows as the main task, so it is cancelled first.
        if (installBusy())
            cancelInstall();
        else
            cancelLogIn();
        break;
    case Action::LogIn:
        logIn();
        break;
    case Action::LogOut:
        logOut();
        break;
    case Action::Play:
        play();
        break;
    case Action::Stop:
        stop();
        break;
    case Action::None:
        break;
    }
    return true;
}

void Backend::dismissError()
{
    if (m_errorKind == ErrorKind::NoError && m_errorMessage.isEmpty())
        return;
    m_errorKind = ErrorKind::NoError;
    m_errorMessage.clear();
    emit errorChanged();
}

void Backend::settingsWritten(const QString &error)
{
    m_settings->writeFinished(error);
}

void Backend::setInstallState(InstallState state)
{
    if (state == m_install)
        return;
    m_install = state;
    updateMoveAllowed();
    emit stateChanged();
}

void Backend::setLoginState(LoginState state)
{
    if (state == m_login)
        return;
    m_login = state;
    updateMoveAllowed();
    emit stateChanged();
}

void Backend::setGameState(GameState state)
{
    if (state == m_game)
        return;
    m_game = state;
    updateMoveAllowed();
    emit stateChanged();
}

void Backend::setVersions(const QString &installed, const QString &available)
{
    if (installed == m_installedVersion && available == m_availableVersion)
        return;
    m_installedVersion = installed;
    m_availableVersion = available;
    emit stateChanged();
}

void Backend::setProgress(const Progress &progress)
{
    if (progress == m_progress)
        return;
    m_progress = progress;
    emit progressChanged();
}

void Backend::reportError(ErrorKind kind, const QString &message)
{
    if (kind == m_errorKind && message == m_errorMessage)
        return;
    m_errorKind = kind;
    m_errorMessage = message;
    emit errorChanged();
}

} // namespace tavern::app
