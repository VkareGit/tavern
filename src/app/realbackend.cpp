#include "realbackend.h"

#include "canceltoken.h"
#include "clientconfig.h"
#include "gameoptions.h"
#include "gamestatus.h"
#include "installer.h"
#include "preflight.h"
#include "tokenfile.h"
#include "version.h"

#include <QCoreApplication>
#include <QDir>
#include <QMetaObject>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <thread>

#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/lsan_interface.h>
#endif

namespace tavern::app {

namespace {

using WindowError = Backend::ErrorKind;

bool diskFull(const QString &message)
{
    return message.contains(QString::fromLocal8Bit(std::strerror(ENOSPC))) || message.contains(QLatin1String("No space left on device"));
}

bool lockKind(const QString &name)
{
    return name == QLatin1String("game-running") || name == QLatin1String("install-running") || name == QLatin1String("selftest-running");
}

// An install's or a verify's failure, by what the user can do about it.
WindowError windowKind(const Error &error, const QString &kindName, bool verifying)
{
    if (lockKind(kindName))
        return WindowError::Busy;
    if (kindName == QLatin1String("stand-ins-outdated"))
        return WindowError::Unsupported;
    switch (error.kind) {
    case tavern::ErrorKind::Network:
    case tavern::ErrorKind::Mismatch:
        // Every retry and mirror failed or sent the wrong bytes: the way to
        // the data is the problem, and another try later is the remedy.
        return WindowError::Network;
    case tavern::ErrorKind::NotFound:
        return verifying ? WindowError::Damaged : WindowError::Network;
    case tavern::ErrorKind::Io:
        return diskFull(error.message) ? WindowError::DiskFull : WindowError::FileAccess;
    case tavern::ErrorKind::Malformed:
    case tavern::ErrorKind::Unsupported:
    case tavern::ErrorKind::TooLarge:
        return WindowError::Unsupported;
    case tavern::ErrorKind::Ambiguous:
        return WindowError::Internal;
    }
    return WindowError::Internal;
}

WindowError windowKind(launch::LaunchError kind, const QString &message)
{
    using L = launch::LaunchError;
    switch (kind) {
    case L::GameDataMissing:
    case L::GameDataCorrupt:
    case L::PlayerMissing:
    case L::PlayerVersionMismatch:
    case L::PlayerChanged:
    case L::StandInMissing:
    case L::StandInChanged:
    case L::DllmapMissing:
    case L::ClientConfigMissing:
    case L::ClientConfigInvalid:
        return WindowError::Damaged;
    case L::StandInsOutdated:
        return WindowError::Unsupported;
    case L::TokenMissing:
        return WindowError::Login;
    case L::InvalidSetting:
    case L::PrefixNotFound:
    case L::StartFailed:
        return WindowError::Launch;
    case L::FileError:
        return diskFull(message) ? WindowError::DiskFull : WindowError::FileAccess;
    case L::GameRunning:
    case L::InstallRunning:
    case L::SelfTestRunning:
        return WindowError::Busy;
    }
    return WindowError::Internal;
}

QString withAction(const launch::LaunchFailure &failure)
{
    return failure.action.isEmpty() ? failure.message : failure.message + QStringLiteral(". ") + failure.action;
}

// The environment text of the settings as NAME=value entries: blank lines
// and # comments skipped, as Settings::checkEnvironment reads them.
QStringList environmentEntries(const QString &text)
{
    QStringList entries;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const qsizetype equals = line.indexOf(QLatin1Char('='));
        if (equals <= 0)
            continue;
        entries.append(line.left(equals).trimmed() + QLatin1Char('=') + line.mid(equals + 1));
    }
    return entries;
}

// The end of a game that went wrong, with the end of its logs.
QString exitText(const launch::ExitReport &report)
{
    QString text = report.outcome == launch::ExitReport::Outcome::FailedStart
                       ? QStringLiteral("Hearthstone ended %1 s after it started").arg(double(report.runtimeMs) / 1000.0, 0, 'f', 1)
                       : QStringLiteral("Hearthstone ended after %1 s").arg(double(report.runtimeMs) / 1000.0, 0, 'f', 0);
    text += report.signal != 0 ? QStringLiteral(" (signal %1).").arg(report.signal) : QStringLiteral(" (status %1).").arg(report.exitCode);
    text += QStringLiteral("\n\nEnd of Player.log (%1):\n%2").arg(report.playerLog,
                                                                 report.playerLogTail.isEmpty() ? QStringLiteral("(not written by this start)")
                                                                                                : report.playerLogTail.trimmed());
    text += QStringLiteral("\n\nEnd of the game's output (%1):\n%2").arg(report.outputLog,
                                                                         report.outputTail.isEmpty() ? QStringLiteral("(empty)")
                                                                                                     : report.outputTail.trimmed());
    return text;
}

// Install progress for the window: at most five updates a second, the
// speed over the last few seconds of bytes received.
class ProgressMeter {
public:
    explicit ProgressMeter(std::function<void(const Backend::Progress &)> send) : m_send(std::move(send)) { m_clock.start(); }

    void operator()(const install::InstallEvent &event)
    {
        if (!event.tick)
            return;
        const qint64 now = m_clock.elapsed();
        const qint64 received = event.phase == install::InstallPhase::Fetch ? event.bytesReceived : event.bytesDone;
        if (event.phase != m_phase) {
            m_phase = event.phase;
            m_windowStart = now;
            m_windowBytes = received;
            m_speed = 0;
        }
        const bool finished = event.bytesTotal > 0 && event.bytesDone >= event.bytesTotal;
        if (!finished && now - m_lastSend < 200)
            return;
        const qint64 span = now - m_windowStart;
        if (span >= 500)
            m_speed = (received - m_windowBytes) * 1000 / span;
        if (span >= 4000) {
            m_windowStart = now;
            m_windowBytes = received;
        }
        m_lastSend = now;
        m_send(Backend::Progress{event.bytesDone, event.bytesTotal, event.filesDone, event.filesTotal, std::max<qint64>(0, m_speed)});
    }

private:
    std::function<void(const Backend::Progress &)> m_send;
    QElapsedTimer m_clock;
    install::InstallPhase m_phase = install::InstallPhase::Done;
    qint64 m_lastSend = -1000;
    qint64 m_windowStart = 0;
    qint64 m_windowBytes = 0;
    qint64 m_speed = 0;
};

} // namespace

namespace {

// The settings page's names for the game's options (settings.h
// gameSettings) and the options they set (src/game/gameoptions.h).
const QList<QPair<QString, game::GameOption>> &gameOptionNames()
{
    using O = game::GameOption;
    static const QList<QPair<QString, O>> names = {
        {"soundVolume", O::SoundVolume},       {"musicVolume", O::MusicVolume},
        {"effectsVolume", O::EffectsVolume},   {"dialogueVolume", O::DialogueVolume},
        {"ambienceVolume", O::AmbienceVolume}, {"monoSound", O::MonoSound},
        {"backgroundSound", O::BackgroundSound},
        {"screenShake", O::ScreenShake},       {"streamerMode", O::StreamerMode},
        {"narrativeAutoplay", O::NarrativeAutoplay}, {"signatureText", O::SignatureText},
    };
    return names;
}

// The screen mode and window size as the Unity player's start arguments
// (card doc-9: the game overwrites a size written into its options file
// before it starts, and its own code does not set the first mode; Unity
// documents -screen-fullscreen, -screen-width and -screen-height,
// https://docs.unity3d.com/6000.3/Documentation/Manual/PlayerCommandLineArguments.html).
QStringList screenArguments(const SettingsValues &values)
{
    QStringList arguments;
    if (values.screenMode != SettingsValues::ScreenMode::Game)
        arguments << QStringLiteral("-screen-fullscreen")
                  << (values.screenMode == SettingsValues::ScreenMode::Fullscreen ? QStringLiteral("1") : QStringLiteral("0"));
    const QStringList size = values.windowSize.split(QLatin1Char('x'));
    if (size.size() == 2)
        arguments << QStringLiteral("-screen-width") << size.at(0) << QStringLiteral("-screen-height") << size.at(1);
    return arguments;
}

} // namespace

// What a job needs from the window's side, copied when it is posted, so
// the engine thread never reads the backend's members.
struct RealBackend::EngineSetup {
    Locations locations;
    SettingsValues values;
    QList<QUrl> patchService;
    QList<QUrl> cdnMirrors;
    QUrl unityApi;
    bool unityAllowHttp = false;
    std::optional<net::Settings> network;
    net::Settings checkNetwork;
    QProcessEnvironment session;

    install::InstallSettings install() const
    {
        install::InstallSettings settings;
        settings.gameDir = locations.gameDirectory;
        settings.storeRoot = locations.store;
        settings.region = values.region;
        settings.locale = values.gameLocale;
        settings.standInsDir = locations.standIns;
        if (network) {
            settings.network.settings = *network;
            settings.unity.network = *network;
        } else {
            settings.network.settings.parallel = 8;
        }
        if (!patchService.isEmpty())
            settings.network.patchService = patchService;
        settings.network.cdnMirrors = cdnMirrors;
        if (!unityApi.isEmpty())
            settings.unity.apiBase = unityApi;
        settings.unity.allowHttp = unityAllowHttp;
        return settings;
    }

    install::StatusSettings status(bool online) const
    {
        install::StatusSettings settings;
        settings.gameDir = locations.gameDirectory;
        settings.region = values.region;
        settings.locale = values.gameLocale;
        if (!patchService.isEmpty())
            settings.network.patchService = patchService;
        settings.network.settings = checkNetwork;
        settings.offline = !online;
        return settings;
    }

    launch::LaunchSettings launch() const
    {
        launch::LaunchSettings settings;
        settings.commandPrefix = values.commandPrefix;
        settings.extraEnvironment = environmentEntries(values.environment);
        const SettingsValues defaults;
        settings.gameOptions = {
            {game::GameOption::GraphicsQuality, int(values.graphicsQuality), values.graphicsQuality == defaults.graphicsQuality},
            {game::GameOption::FrameRateLimit,
             values.frameRateLimit > 0 ? std::optional<int>(values.frameRateLimit) : std::nullopt,
             values.frameRateLimit == defaults.frameRateLimit},
            {game::GameOption::VSync, values.vsync ? 1 : 0, values.vsync == defaults.vsync},
        };
        // Task 62: the game's own options by their settings name; a name
        // that is not set is "the game decides" (the key is removed if
        // Tavern wrote it before, else left alone).
        for (const auto &[name, option] : gameOptionNames()) {
            const auto found = values.game.constFind(name);
            const bool set = found != values.game.cend();
            settings.gameOptions.append({option, set ? std::optional<int>(*found) : std::nullopt, !set});
        }
        settings.gameArguments = screenArguments(values);
        return settings;
    }
};

// The checks before a start, done on the engine thread.
struct RealBackend::Prepared {
    std::shared_ptr<launch::InstallLock> lock;
    std::optional<launch::LaunchSpec> spec;
    QStringList optionsChanged;
    WindowError errorKind = WindowError::NoError;
    QString error;
};

net::Settings RealBackend::Options::quickCheck()
{
    net::Settings settings;
    settings.parallel = 1;
    settings.connectTimeout = std::chrono::milliseconds(5000);
    settings.stallTimeout = std::chrono::milliseconds(8000);
    settings.retries = 1;
    settings.retryDelay = std::chrono::milliseconds(500);
    settings.maxRetryDelay = std::chrono::milliseconds(1000);
    return settings;
}

RealBackend::RealBackend(Options options, QObject *parent)
    : Backend(parent), m_options(std::move(options)), m_login(std::move(m_options.login))
{
    if (!m_login)
        m_login = std::make_unique<UnavailableLogin>();
    m_login->setParent(nullptr);
    connect(m_login.get(), &LoginProvider::finished, this, &RealBackend::loginFinished);

    m_settingsPath = m_options.settingsPath.isEmpty() ? defaultSettingsPath() : m_options.settingsPath;
    m_locations = mergedLocations(defaultLocations(), m_options.locations);

    m_engineThread.setObjectName(QStringLiteral("tavern-engine"));
    m_fileThread.setObjectName(QStringLiteral("tavern-files"));
    m_engineContext = new QObject;
    m_fileContext = new QObject;
    m_engineContext->moveToThread(&m_engineThread);
    m_fileContext->moveToThread(&m_fileThread);
    m_engineThread.start();
    m_fileThread.start();

    m_poll.setInterval(m_options.pollMs);
    connect(&m_poll, &QTimer::timeout, this, &RealBackend::poll);
    m_foreignKill.setSingleShot(true);
    connect(&m_foreignKill, &QTimer::timeout, this, [this] {
        if (m_foreignGamePid > 0)
            ::kill(-pid_t(m_foreignGamePid), SIGKILL);
    });
}

RealBackend::~RealBackend()
{
    m_poll.stop();
    // Running jobs stop the safe way (as cancel does) and are waited for:
    // quitting a thread under the engine would end its event loops early.
    m_cancelledJob = m_jobId.load();
    QMetaObject::invokeMethod(m_engineContext, [this] {
        if (m_runningToken)
            m_runningToken->cancel();
    }, Qt::QueuedConnection);
    if (m_login)
        m_login->cancel();
    while (m_engineJobs.load() > 0 || m_fileJobs.load() > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    m_engineThread.quit();
    m_fileThread.quit();
    m_engineThread.wait();
    m_fileThread.wait();
    delete m_engineContext;
    delete m_fileContext;

    if (m_process && m_process->isRunning()) {
        // The game outlives Tavern: GameProcess (and QProcess under it)
        // would kill it when destroyed, so the handle is left behind on
        // purpose; the process ends right after, and the lock's record of
        // the game keeps the folder protected until the game ends.
        if (m_lock)
            m_lock->leaveForGame();
        launch::GameProcess *abandoned = m_process.release();
#if defined(__SANITIZE_ADDRESS__)
        // Left on purpose; LeakSanitizer is told so (and of what it holds).
        __lsan_ignore_object(abandoned);
#endif
        static_cast<void>(abandoned);
    }
    m_lock.reset();
}

QString RealBackend::tavernVersion() const
{
    return QString::fromLatin1(tavern::version);
}

bool RealBackend::loginAvailable() const
{
    return m_login->available();
}

QUrl RealBackend::loginComponent() const
{
    return m_login->component();
}

QObject *RealBackend::loginController() const
{
    return m_login->controller();
}

bool RealBackend::frameRateLimitSupported() const
{
    return game::isSupported(game::GameOption::FrameRateLimit);
}

bool RealBackend::vsyncSupported() const
{
    return game::isSupported(game::GameOption::VSync);
}

bool RealBackend::idle() const
{
    return m_engineJobs.load() == 0 && m_fileJobs.load() == 0 && !m_process && !m_pollInFlight;
}

qint64 RealBackend::gameProcessId() const
{
    if (m_process && m_process->isRunning())
        return m_process->processId();
    return m_foreignGamePid;
}

// ---- threads ------------------------------------------------------------------

template <typename F> void RealBackend::toWindow(F &&f)
{
    QMetaObject::invokeMethod(this, std::forward<F>(f), Qt::QueuedConnection);
}

void RealBackend::postEngine(std::function<void(const CancelToken &)> work)
{
    const quint64 id = ++m_jobId;
    ++m_engineJobs;
    QMetaObject::invokeMethod(m_engineContext, [this, id, work = std::move(work)] {
        CancelToken token;
        m_runningJob = id;
        m_runningToken = &token;
        if (m_cancelledJob.load() >= id)
            token.cancel();
        work(token);
        m_runningToken = nullptr;
        m_runningJob = 0;
        --m_engineJobs;
    }, Qt::QueuedConnection);
}

void RealBackend::cancelEngine()
{
    const quint64 id = m_jobId.load();
    m_cancelledJob = id;
    // Delivered by the running job's own event loops, on its thread.
    QMetaObject::invokeMethod(m_engineContext, [this, id] {
        if (m_runningToken && m_runningJob <= id)
            m_runningToken->cancel();
    }, Qt::QueuedConnection);
}

void RealBackend::postFile(std::function<void()> work)
{
    ++m_fileJobs;
    QMetaObject::invokeMethod(m_fileContext, [this, work = std::move(work)] {
        work();
        --m_fileJobs;
    }, Qt::QueuedConnection);
}

RealBackend::EngineSetup RealBackend::setup() const
{
    EngineSetup setup;
    setup.locations = m_locations;
    setup.values = settings()->values();
    setup.patchService = m_options.patchService;
    setup.cdnMirrors = m_options.cdnMirrors;
    setup.unityApi = m_options.unityApi;
    setup.unityAllowHttp = m_options.unityAllowHttp;
    setup.network = m_options.network;
    setup.checkNetwork = m_options.checkNetwork;
    setup.session = m_options.session;
    return setup;
}

// ---- start ----------------------------------------------------------------------

void RealBackend::begin()
{
    if (m_started)
        return;
    m_started = true;
    const QString path = m_settingsPath;
    const QStringList locales = game::knownLocales();
    postFile([this, path, locales] {
        const SettingsFile file = readSettingsFile(path, locales);
        toWindow([this, file] { settingsRead(file); });
    });
}

void RealBackend::settingsRead(const SettingsFile &file)
{
    // Options win over the file, the file over the defaults.
    m_locations = mergedLocations(mergedLocations(defaultLocations(), file.locations), m_options.locations);
    m_settingsRaw = file.raw;
    settings()->load(file.values, game::knownLocales(), file.unreadable);
    m_settingsLoaded = true;
    // A new region or language may name another build: ask again.
    connect(settings(), &Settings::changed, this, [this, region = file.values.region, locale = file.values.gameLocale]() mutable {
        const SettingsValues &now = settings()->values();
        if (now.region == region && now.gameLocale == locale)
            return;
        region = now.region;
        locale = now.gameLocale;
        m_available.reset();
        if (m_engineJobs.load() == 0 && installState() != InstallState::Installing && installState() != InstallState::Verifying &&
            gameState() == GameState::Stopped)
            startStatus(true, false);
    });
    startStatus(true, false);
    m_poll.start();
}

void RealBackend::startStatus(bool online, bool forPlay)
{
    const EngineSetup s = setup();
    postEngine([this, s, online, forPlay](const CancelToken &) {
        // What is on disk first, so the window knows at once; then the
        // network, which may take seconds.
        const install::GameStatusReport local = install::checkGameStatus(s.status(false));
        if (online) {
            toWindow([this, local] { applyStatus(local, false); });
            const install::GameStatusReport report = install::checkGameStatus(s.status(true));
            toWindow([this, report, forPlay] {
                applyStatus(report, true);
                if (forPlay)
                    playChecked(report);
            });
        } else {
            toWindow([this, local, forPlay] {
                applyStatus(local, false);
                if (forPlay)
                    playChecked(local);
            });
        }
    });
}

bool RealBackend::updateDue(const install::GameStatusReport &report) const
{
    if (!report.state)
        return false;
    const SettingsValues &values = settings()->values();
    if (values.region != report.state->region || values.gameLocale != report.state->locale)
        return true;
    return m_available && m_available->buildConfig != report.state->buildConfig;
}

void RealBackend::applyStatus(const install::GameStatusReport &report, bool online)
{
    if (online && report.available)
        m_available = report.available;
    QString available = m_available ? m_available->versionsName : QString();
    setVersions(report.state ? report.state->version : QString(), available);
    if (report.state)
        setInstallState(updateDue(report) ? InstallState::UpdateAvailable : InstallState::Installed);
    else if (!report.stateError.isEmpty())
        setInstallState(InstallState::Installed);
    else
        setInstallState(InstallState::NotInstalled);
    if (!report.stateError.isEmpty() && errorKind() == ErrorKind::NoError && online)
        reportError(ErrorKind::Damaged, QStringLiteral("the install state cannot be read: %1").arg(report.stateError));
    if (loginState() != LoginState::LoggingIn)
        setLoginState(report.tokenPresent ? LoginState::LoggedIn : LoginState::LoggedOut);
    pollAnswered(report.tokenPresent, report.lock);
}

// ---- install and verify --------------------------------------------------------

void RealBackend::startInstall()
{
    runInstall(false);
}

void RealBackend::runInstall(bool thenPlay)
{
    setInstallState(InstallState::Installing);
    setProgress({});
    const EngineSetup s = setup();
    postEngine([this, s, thenPlay](const CancelToken &token) {
        install::InstallSettings settings = s.install();
        settings.cancel = &token;
        ProgressMeter meter([this](const Progress &progress) { toWindow([this, progress] { setProgress(progress); }); });
        settings.onEvent = [&meter](const install::InstallEvent &event) {
            if (!event.tick && !event.message.isEmpty())
                qInfo().noquote() << "install:" << install::nameOf(event.phase) << event.message;
            meter(event);
        };
        const install::InstallOutcome outcome = install::installGame(settings);
        const bool cancelled = outcome.cancelled || token.cancelled();
        std::optional<VersionRecord> installed;
        if (outcome.ok()) {
            VersionRecord record;
            record.region = s.values.region;
            record.versionsName = outcome.report->version;
            record.buildId = outcome.report->buildId;
            record.buildConfig = outcome.report->buildConfig;
            record.cdnConfig = outcome.report->cdnConfig;
            installed = record;
        }
        const WindowError kind = outcome.ok() || cancelled ? WindowError::NoError : windowKind(outcome.error, outcome.errorKind, false);
        const QString message = outcome.error.message;
        const install::GameStatusReport after = install::checkGameStatus(s.status(false));
        toWindow([this, after, installed, cancelled, kind, message, thenPlay] {
            // The install brought the newest build the servers named.
            if (installed)
                m_available = installed;
            setProgress({});
            applyStatus(after, false);
            installEnded(installed.has_value(), cancelled, kind, message, thenPlay);
        });
    });
}

void RealBackend::installEnded(bool ok, bool cancelled, ErrorKind kind, const QString &message, bool thenPlay)
{
    if (!ok && !cancelled)
        reportError(kind, message);
    if (ok && thenPlay && gameState() == GameState::Stopped && !m_stopRequested) {
        setGameState(GameState::Starting);
        startLaunchPrep();
    }
}

void RealBackend::startVerify()
{
    setInstallState(InstallState::Verifying);
    setProgress({});
    const EngineSetup s = setup();
    postEngine([this, s](const CancelToken &token) {
        install::VerifySettings settings;
        settings.install = s.install();
        settings.install.cancel = &token;
        ProgressMeter meter([this](const Progress &progress) { toWindow([this, progress] { setProgress(progress); }); });
        settings.install.onEvent = [&meter](const install::InstallEvent &event) {
            if (!event.tick && !event.message.isEmpty())
                qInfo().noquote() << "verify:" << event.message;
            meter(event);
        };
        const install::VerifyOutcome outcome = install::verifyGame(settings);
        const bool cancelled = outcome.cancelled || token.cancelled();
        const WindowError kind = outcome.ok() || cancelled ? WindowError::NoError : windowKind(outcome.error, outcome.errorKind, true);
        const QString message = outcome.error.message;
        if (outcome.ok())
            qInfo().noquote() << "verify:" << outcome.report->checked << "files checked," << outcome.report->problems.size()
                              << "problems" << (outcome.report->repair ? "repaired" : "");
        const install::GameStatusReport after = install::checkGameStatus(s.status(false));
        toWindow([this, after, cancelled, kind, message] {
            setProgress({});
            applyStatus(after, false);
            if (kind != WindowError::NoError && !cancelled)
                reportError(kind, message);
        });
    });
}

void RealBackend::cancelInstall()
{
    cancelEngine();
}

// ---- play -----------------------------------------------------------------------

void RealBackend::play()
{
    m_stopRequested = false;
    setGameState(GameState::Starting);
    if (settings()->values().updateBeforePlaying)
        startStatus(true, true);
    else
        startLaunchPrep();
}

void RealBackend::playChecked(const install::GameStatusReport &report)
{
    if (m_stopRequested) {
        setGameState(GameState::Stopped);
        return;
    }
    if (report.versionError)
        qInfo().noquote() << "play: the newest version is not known, starting the installed one:" << report.versionError->message;
    if (updateDue(report)) {
        // Installed first; the start follows when the install ends well.
        setGameState(GameState::Stopped);
        runInstall(true);
        return;
    }
    startLaunchPrep();
}

void RealBackend::startLaunchPrep()
{
    const EngineSetup s = setup();
    postEngine([this, s](const CancelToken &) {
        auto prepared = std::make_shared<Prepared>();
        const auto send = [this, prepared] { toWindow([this, prepared] { launchPrepared(prepared); }); };
        const QString gameDir = QDir::cleanPath(QDir(s.locations.gameDirectory).absolutePath());
        // Held from here to the end of the game, so nothing installs,
        // repairs or self-tests the folder under it and the options file
        // is written only while the game is not running.
        auto lock = launch::InstallLock::acquire(gameDir, launch::LockPurpose::Play, QStringLiteral("tavern (window)"));
        if (!lock) {
            prepared->errorKind = windowKind(lock.failure().kind, lock.failure().message);
            prepared->error = withAction(lock.failure());
            return send();
        }
        prepared->lock = std::make_shared<launch::InstallLock>(std::move(lock).value());
        const launch::PreflightReport report = launch::checkLaunchable(gameDir, launch::LaunchPurpose::Play);
        if (!report.launchable()) {
            QStringList lines;
            for (const launch::LaunchFailure &problem : report.problems)
                lines.append(withAction(problem));
            prepared->errorKind = windowKind(report.problems.front().kind, report.problems.front().message);
            prepared->error = lines.join(QLatin1Char('\n'));
            prepared->lock.reset();
            return send();
        }
        auto user = game::currentGameUser();
        if (!user) {
            prepared->errorKind = WindowError::Launch;
            prepared->error = user.failure().message;
            prepared->lock.reset();
            return send();
        }
        auto profile = game::makeGameProfile(gameDir, QDir::cleanPath(QDir(s.locations.gameHome).absolutePath()), user.value());
        if (!profile) {
            prepared->errorKind = WindowError::FileAccess;
            prepared->error = profile.failure().message;
            prepared->lock.reset();
            return send();
        }
        auto spec = launch::buildLaunchSpec(profile.value(), s.session, s.launch());
        if (!spec) {
            prepared->errorKind = windowKind(spec.failure().kind, spec.failure().message);
            prepared->error = withAction(spec.failure());
            prepared->lock.reset();
            return send();
        }
        auto ready = launch::prepareGame(*spec);
        if (!ready) {
            prepared->errorKind = windowKind(ready.failure().kind, ready.failure().message);
            prepared->error = withAction(ready.failure());
            prepared->lock.reset();
            return send();
        }
        prepared->spec = *spec;
        prepared->optionsChanged = ready->optionsChanged;
        if (ready->graphicsSetToLow)
            prepared->optionsChanged.append(QStringLiteral("graphicsquality=0"));
        send();
    });
}

void RealBackend::launchPrepared(const std::shared_ptr<Prepared> &prepared)
{
    if (prepared->errorKind != ErrorKind::NoError) {
        setGameState(GameState::Stopped);
        reportError(prepared->errorKind, prepared->error);
        return;
    }
    if (m_stopRequested) {
        setGameState(GameState::Stopped);
        return;
    }
    m_lock = prepared->lock;
    m_lastLaunch = prepared->spec;
    m_lastOptionsChanged = prepared->optionsChanged;
    if (!prepared->optionsChanged.isEmpty())
        qInfo().noquote() << "play: options.txt:" << prepared->optionsChanged.join(QStringLiteral(", "));
    m_process = std::make_unique<launch::GameProcess>(*prepared->spec);
    m_process->setEarlyExitMs(m_options.earlyExitMs);
    connect(m_process.get(), &launch::GameProcess::started, this, [this](qint64 pid) {
        // Not fatal: the lock still holds; only a killed Tavern would then
        // leave the running game unprotected.
        if (m_lock)
            static_cast<void>(m_lock->setGameProcess(pid));
        if (gameState() == GameState::Starting)
            setGameState(GameState::Running);
        if (m_stopRequested)
            m_process->stop(m_options.stopGrace);
    });
    connect(m_process.get(), &launch::GameProcess::finished, this, &RealBackend::gameEnded);
    connect(m_process.get(), &launch::GameProcess::failedToStart, this, [this](const launch::LaunchFailure &failure) {
        m_process.release()->deleteLater();
        m_lock.reset();
        setGameState(GameState::Stopped);
        reportError(ErrorKind::Launch, withAction(failure));
    });
    if (auto started = m_process->start(); !started) {
        m_process.reset();
        m_lock.reset();
        setGameState(GameState::Stopped);
        reportError(windowKind(started.failure().kind, started.failure().message), withAction(started.failure()));
    }
}

void RealBackend::gameEnded(const launch::ExitReport &report)
{
    // The handle emitted this signal; it goes once the signal returns.
    m_process.release()->deleteLater();
    m_lock.reset();
    setGameState(GameState::Stopped);
    qInfo().noquote() << "play: the game" << launch::nameOf(report.outcome) << "after" << report.runtimeMs << "ms, status" << report.exitCode
                      << "signal" << report.signal;
    const bool crashed = report.outcome == launch::ExitReport::Outcome::Exited && report.signal != 0;
    if (report.outcome == launch::ExitReport::Outcome::FailedStart || crashed)
        reportError(ErrorKind::Launch, exitText(report));
}

void RealBackend::stop()
{
    m_stopRequested = true;
    setGameState(GameState::Stopping);
    if (m_process && m_process->isRunning()) {
        m_process->stop(m_options.stopGrace);
    } else if (m_foreignGamePid > 0) {
        // A game another Tavern started: its own session, so its group.
        ::kill(-pid_t(m_foreignGamePid), SIGTERM);
        m_foreignKill.start(int(m_options.stopGrace.count()));
    }
    // Otherwise the checks before the start are still running; their end
    // sees the request.
}

// ---- the lock and the token, every few seconds ----------------------------------

void RealBackend::poll()
{
    if (m_pollInFlight || !m_settingsLoaded)
        return;
    m_pollInFlight = true;
    const QString gameDir = m_locations.gameDirectory;
    postFile([this, gameDir] {
        const bool token = game::tokenFilePresent(gameDir);
        const auto holder = launch::currentLockHolder(gameDir);
        toWindow([this, token, holder] {
            m_pollInFlight = false;
            pollAnswered(token, holder);
        });
    });
}

void RealBackend::pollAnswered(bool tokenPresent, const std::optional<launch::LockHolder> &holder)
{
    if (loginState() != LoginState::LoggingIn)
        setLoginState(tokenPresent ? LoginState::LoggedIn : LoginState::LoggedOut);
    if (m_process || m_lock)
        return;
    // A game recorded in a lock this backend does not hold: started by a
    // Tavern that has quit, or by another one (the checks before our own
    // start hold the lock with no game recorded yet).
    const bool foreignGame = holder && holder->purpose == launch::LockPurpose::Play && holder->gamePid > 0;
    if (foreignGame && (gameState() == GameState::Stopped || m_foreignGamePid > 0)) {
        if (m_foreignGamePid == 0)
            qInfo().noquote() << "the game is running already (pid" << holder->gamePid << "), started by" << holder->command;
        m_foreignGamePid = holder->gamePid;
        if (gameState() == GameState::Stopped)
            setGameState(GameState::Running);
    } else if (!foreignGame && m_foreignGamePid > 0) {
        m_foreignGamePid = 0;
        m_foreignKill.stop();
        setGameState(GameState::Stopped);
    }
}

// ---- login ------------------------------------------------------------------------

std::optional<game::GameProfile> RealBackend::profile() const
{
    auto user = game::currentGameUser();
    if (!user)
        return std::nullopt;
    auto made = game::makeGameProfile(QDir::cleanPath(QDir(m_locations.gameDirectory).absolutePath()),
                                      QDir::cleanPath(QDir(m_locations.gameHome).absolutePath()), user.value());
    if (!made)
        return std::nullopt;
    return made.value();
}

void RealBackend::logIn()
{
    // The token is saved in the game directory (doc-7), which does not exist
    // before the first install; the window offers "Log in" from the start
    // ("You can log in while the download runs"), so the directory is made
    // here, empty, as the user asks to log in. The installer installs into
    // it and keeps the token (tests/realbackend logs in before installing).
    QDir().mkpath(m_locations.gameDirectory);
    setLoginState(LoginState::LoggingIn);
    m_login->setProfile(profile());
    m_login->setPageStyle(settings()->values().loginPageStyle);
    m_login->start();
}

void RealBackend::cancelLogIn()
{
    m_login->cancel();
}

void RealBackend::loginFinished(const LoginOutcome &outcome)
{
    // Logged in means a token file is there, whatever the login says.
    const QString gameDir = m_locations.gameDirectory;
    postFile([this, gameDir, outcome] {
        const bool token = game::tokenFilePresent(gameDir);
        toWindow([this, token, outcome] {
            setLoginState(token ? LoginState::LoggedIn : LoginState::LoggedOut);
            // A failure the login's own view explained is not repeated.
            if (outcome.end == LoginOutcome::End::Failed && !outcome.explained)
                reportError(ErrorKind::Login, outcome.message);
        });
    });
}

void RealBackend::logOut()
{
    const QString gameDir = m_locations.gameDirectory;
    postFile([this, gameDir] {
        const auto removed = game::removeTokenFile(gameDir);
        const bool token = game::tokenFilePresent(gameDir);
        const QString error = removed ? QString() : removed.failure().message;
        toWindow([this, token, error] {
            setLoginState(token ? LoginState::LoggedIn : LoginState::LoggedOut);
            if (!error.isEmpty())
                reportError(ErrorKind::FileAccess, error);
        });
    });
}

// ---- settings -------------------------------------------------------------------

void RealBackend::writeSettings(const SettingsValues &values)
{
    if (!m_settingsLoaded) {
        settingsWritten(QStringLiteral("%1 is still being read").arg(m_settingsPath));
        return;
    }
    const QJsonObject raw = m_settingsRaw;
    m_settingsRaw = settingsObject(values, raw);
    const QString path = m_settingsPath;
    postFile([this, path, values, raw] {
        const QString error = writeSettingsFile(path, values, raw);
        toWindow([this, error] { settingsWritten(error); });
    });
}

} // namespace tavern::app
