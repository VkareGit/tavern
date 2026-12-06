// SPDX-License-Identifier: GPL-3.0-or-later
#include "realbackend.h"

#include "canceltoken.h"
#include "clientconfig.h"
#include "foldercheck.h"
#include "foldermove.h"
#include "gameend.h"
#include "gamehome.h"
#include "gamelogs.h"
#include "gameoptions.h"
#include "gamestatus.h"
#include "installer.h"
#include "loginlog.h"
#include "preflight.h"
#include "places.h"
#include "processref.h"
#include "savedlocations.h"
#include "tokenfile.h"
#include "tokenplace.h"
#include "version.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QProcess>
#include <QTimer>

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

// What "Show details" says about a failure of the launch area: its
// message. Its action is a command for the command line ("tavern verify
// --game-dir DIR", "stubs/build ..."), which the window never shows; the
// window's own advice and buttons say what to do.
QString detailsOf(const launch::LaunchFailure &failure)
{
    return failure.message;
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

// Install progress for the window: at most five updates a second (the
// first of each phase and the last of a download or a check always), the
// speed over the last few seconds of bytes received. A check of the files
// travels the same way: the engine's ticks of phases Check and
// Hash, which say so in the progress's stage.
class ProgressMeter {
public:
    explicit ProgressMeter(std::function<void(const Backend::Progress &)> send) : m_send(std::move(send)) { m_clock.start(); }

    void operator()(const install::InstallEvent &event)
    {
        if (!event.tick)
            return;
        const qint64 now = m_clock.elapsed();
        const qint64 received = event.phase == install::InstallPhase::Fetch ? event.bytesReceived : event.bytesDone;
        const bool newPhase = event.phase != m_phase;
        if (newPhase) {
            m_phase = event.phase;
            m_windowStart = now;
            m_windowBytes = received;
            m_speed = 0;
        }
        const auto stage = event.phase == install::InstallPhase::Check  ? Backend::ProgressStage::Checking
                           : event.phase == install::InstallPhase::Hash ? Backend::ProgressStage::Hashing
                                                                        : Backend::ProgressStage::Transfer;
        const bool finished = event.bytesTotal > 0 ? event.bytesDone >= event.bytesTotal
                                                   : stage == Backend::ProgressStage::Checking && event.filesDone >= event.filesTotal;
        if (!finished && !newPhase && now - m_lastSend < 200)
            return;
        const qint64 span = now - m_windowStart;
        if (span >= 500)
            m_speed = (received - m_windowBytes) * 1000 / span;
        if (span >= 4000) {
            m_windowStart = now;
            m_windowBytes = received;
        }
        m_lastSend = now;
        m_send(Backend::Progress{event.bytesDone, event.bytesTotal, event.filesDone, event.filesTotal, std::max<qint64>(0, m_speed), stage});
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

// The patch service's answer to one version check.
struct RealBackend::VersionAnswer {
    std::optional<VersionRecord> available;
    std::optional<Error> error;
    // The check gave way before the answer came (closing, or an operation
    // the user started).
    bool cancelled = false;
};

// The versions table through install::checkGameStatus, with the job's
// token: a cancel of the job (an operation the user starts, or closing)
// ends its request, queued or waiting for a retry too, at once, so no
// request outlives the operation that asked for it.
RealBackend::VersionAnswer RealBackend::askVersion(const install::StatusSettings &settings, const CancelToken &token)
{
    VersionAnswer answer;
    if (token.cancelled()) {
        answer.cancelled = true;
        return answer;
    }
    install::StatusSettings online = settings;
    online.offline = false;
    online.network.cancel = &token;
    const install::GameStatusReport report = install::checkGameStatus(online);
    if (token.cancelled()) {
        answer.cancelled = true;
        return answer;
    }
    answer.available = report.available;
    answer.error = report.versionError;
    return answer;
}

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
// (the game overwrites a size written into its options file before it
// starts, as our trials showed, and its own code does not set the first mode; Unity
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
    // What the window was started with, to ask the resolver again.
    locations::Overrides given;
    SettingsValues values;
    QList<QUrl> patchService;
    QList<QUrl> cdnMirrors;
    QUrl unityApi;
    bool unityAllowHttp = false;
    std::optional<net::Settings> network;
    net::Settings checkNetwork;
    QProcessEnvironment session;
    QString loginRecord;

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
        settings.loginRecord = loginRecord;
        return settings;
    }

    launch::LaunchSettings launch() const
    {
        launch::LaunchSettings settings;
        settings.commandPrefix = values.commandPrefix;
        settings.extraEnvironment = Settings::environmentEntries(values.environment);
        const SettingsValues defaults;
        settings.gameOptions = {
            {game::GameOption::GraphicsQuality, int(values.graphicsQuality), values.graphicsQuality == defaults.graphicsQuality},
            {game::GameOption::FrameRateLimit,
             values.frameRateLimit > 0 ? std::optional<int>(values.frameRateLimit) : std::nullopt,
             values.frameRateLimit == defaults.frameRateLimit},
            {game::GameOption::VSync, values.vsync ? 1 : 0, values.vsync == defaults.vsync},
        };
        // The game's own options by their settings name; a name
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

    m_settingsPath = m_options.settingsPath.isEmpty() ? locations::defaultSettingsPath() : m_options.settingsPath;
    m_loginRecord = m_options.loginRecord.isEmpty() ? game::defaultLoginRecordPath() : m_options.loginRecord;
    // Until the settings are read, only what the options name.
    m_locations = m_options.locations;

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
    // Due after the grace period of a Stop: to the process Stop was asked
    // for, never to whatever the lock names by then.
    connect(&m_foreignKill, &QTimer::timeout, this, [this] {
        if (m_foreignStop)
            m_foreignStop->signalGroup(SIGKILL);
    });
}

RealBackend::~RealBackend()
{
    m_closing = true;
    m_poll.stop();
    // Running and queued jobs stop the safe way (as cancel does) and are
    // waited for: quitting a thread under the engine would end its event
    // loops early. The version check ends at once (askVersion).
    cancelEngine();
    // A folder copy sees this between its chunks.
    if (m_folderStop)
        m_folderStop->store(true);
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

void RealBackend::postEngine(std::function<void(const CancelToken &)> work, JobKind kind)
{
    const quint64 id = ++m_jobId;
    ++m_engineJobs;
    {
        const std::lock_guard<std::mutex> guard(m_engineMutex);
        m_engineQueue.push_back(EngineJob{id, kind, std::move(work)});
    }
    QMetaObject::invokeMethod(m_engineContext, [this] { runEngineJobs(); }, Qt::QueuedConnection);
    // An operation the user started does not wait for the start-up check's
    // answer from the patch service: the check gives way (and is asked
    // again when its cancelled answer reaches the window).
    if (kind == JobKind::Operation) {
        m_advisoryCancelled = id - 1;
        deliverCancel();
    }
}

void RealBackend::runEngineJobs()
{
    // Called again from inside a running job's local event loop when the
    // next job is posted: that job waits for this loop's turn.
    if (m_engineBusy)
        return;
    m_engineBusy = true;
    for (;;) {
        EngineJob job;
        {
            const std::lock_guard<std::mutex> guard(m_engineMutex);
            if (m_engineQueue.empty())
                break;
            job = std::move(m_engineQueue.front());
            m_engineQueue.pop_front();
        }
        CancelToken token;
        m_runningJob = job.id;
        m_runningKind = job.kind;
        m_runningToken = &token;
        if (m_cancelledJob.load() >= job.id || (job.kind == JobKind::Advisory && m_advisoryCancelled.load() >= job.id))
            token.cancel();
        job.work(token);
        m_runningToken = nullptr;
        m_runningJob = 0;
        --m_engineJobs;
    }
    m_engineBusy = false;
}

void RealBackend::deliverCancel()
{
    // Delivered by the running job's own event loops, on its thread.
    QMetaObject::invokeMethod(m_engineContext, [this] {
        if (!m_runningToken || m_runningToken->cancelled())
            return;
        if (m_runningJob <= m_cancelledJob.load()
            || (m_runningKind == JobKind::Advisory && m_runningJob <= m_advisoryCancelled.load()))
            m_runningToken->cancel();
    }, Qt::QueuedConnection);
}

void RealBackend::cancelEngine()
{
    m_cancelledJob = m_jobId.load();
    deliverCancel();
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
    setup.given = overrides();
    setup.values = settings()->values();
    setup.patchService = m_options.patchService;
    setup.cdnMirrors = m_options.cdnMirrors;
    setup.unityApi = m_options.unityApi;
    setup.unityAllowHttp = m_options.unityAllowHttp;
    setup.network = m_options.network;
    setup.checkNetwork = m_options.checkNetwork;
    setup.session = m_options.session;
    setup.loginRecord = m_loginRecord;
    return setup;
}

// ---- start ----------------------------------------------------------------------

// Where everything is, read on the file thread or the engine thread: the
// resolver (which puts an interrupted move right first), an older
// settings file whose places make one folder written as that folder, and
// what an earlier install left when nothing is chosen.
struct RealBackend::Where {
    locations::Layout layout;
    locations::FoundInstall found;
    // The older shape could not be written as a folder.
    QString problem;
    // The folder the first run proposes (foldercheck.h proposedFolder).
    QString proposed;
};

namespace {

RealBackend::Where locate(const locations::Overrides &overrides)
{
    RealBackend::Where where;
    where.layout = locations::resolve(overrides, locations::NeedAll);
    if (where.layout.derivedFromOldShape) {
        const locations::ChoiceOutcome kept = locations::chooseFolder(where.layout.settingsPath, where.layout.folder, true);
        if (kept.ok)
            where.layout = locations::resolve(overrides, locations::NeedAll);
        else
            where.problem = kept.error;
    }
    if (!where.layout.chosen()) {
        where.found = locations::findEarlierInstall();
        where.proposed = locations::proposedFolder();
    }
    return where;
}

bool samePlaces(const Locations &a, const locations::Places &b)
{
    return a.gameDirectory == b.gameDirectory && a.gameHome == b.gameHome && a.store == b.store;
}

void takePlaces(Locations &into, const locations::Layout &layout)
{
    into.gameDirectory = layout.places.gameDirectory;
    into.gameHome = layout.places.gameHome;
    into.store = layout.places.store;
    into.standIns = layout.standIns;
}

// On the engine thread, before an operation that may write the game
// directory or make its parent: the game directory's lock of the places the
// settings name now. A folder another Tavern moved since the window last
// looked is followed: `places` are updated (and
// `changed` set), and the lock is taken there. The settings are read under
// the lock, so a move cannot slip in between (a move holds the same lock).
// When the lock cannot be taken, `failure` says why and the caller goes on
// as before (the operation takes the lock itself and says the same).
std::optional<launch::InstallLock> lockCurrentPlaces(Locations &places, const locations::Overrides &given, launch::LockPurpose purpose,
                                                     const QString &command, bool &changed, std::optional<launch::LaunchFailure> &failure)
{
    for (int round = 0; round < 4; ++round) {
        // An interrupted move is put right by the resolver first, without
        // the lock (its recovery takes it).
        const locations::Layout before = locations::resolve(given, locations::NeedAll);
        if (before.chosen() && !samePlaces(places, before.places)) {
            takePlaces(places, before);
            changed = true;
        }
        auto lock = launch::InstallLock::acquire(QDir::cleanPath(QDir(places.gameDirectory).absolutePath()), purpose, command);
        // Again with the lock held: a move that ended meanwhile shows here.
        // (A journal still kept cannot be recovered now, this lock being
        // held; the resolver then answers "moving" and the places stay.)
        const locations::Layout now = locations::resolve(given, locations::NeedAll);
        if (now.chosen() && !samePlaces(places, now.places)) {
            takePlaces(places, now);
            changed = true;
            continue;
        }
        if (!lock) {
            failure = lock.failure();
            return std::nullopt;
        }
        return std::move(lock).value();
    }
    return std::nullopt;
}

FolderState::Finding windowFinding(locations::Finding finding)
{
    static_assert(int(locations::Finding::LittleRoom) == int(FolderState::Finding::LittleRoom));
    return FolderState::Finding(int(finding));
}

// A check as the window shows it (paths as a person reads them).
FolderState::Check shownCheck(const locations::FolderCheck &check)
{
    FolderState::Check shown;
    shown.candidate = locations::shownPath(check.asked);
    shown.candidatePath = check.asked;
    shown.realPath = check.real == check.asked ? QString() : locations::shownPath(check.real);
    shown.finding = windowFinding(check.refusal);
    shown.warning = windowFinding(check.warning);
    shown.freeBytes = double(check.freeBytes);
    shown.neededBytes = double(check.neededBytes);
    shown.downloadBytes = double(check.downloadBytes);
    shown.holdsGame = check.holdsGame;
    shown.kept = check.kept;
    shown.suggestion = check.suggestion.isEmpty() ? QString() : locations::shownPath(check.suggestion);
    shown.suggestionPath = check.suggestion;
    return shown;
}

} // namespace

locations::Overrides RealBackend::overrides() const
{
    return locations::Overrides{m_settingsPath, m_options.folder, m_options.locations.gameDirectory, m_options.locations.gameHome,
                                m_options.locations.store, m_options.locations.standIns};
}

void RealBackend::begin()
{
    if (m_started)
        return;
    m_started = true;
    // The first run's first page depends on how this Tavern is installed
    // (startSelfInstall, after the settings are read).
    if (m_options.selfInstall)
        thisTavern()->expectFacts(m_options.selfInstallWait);
    const QString path = m_settingsPath;
    const QStringList locales = game::knownLocales();
    const locations::Overrides given = overrides();
    postFile([this, path, locales, given] {
        const SettingsFile file = readSettingsFile(path, locales);
        const Where where = locate(given);
        toWindow([this, file, where] { settingsRead(file, where); });
    });
}

void RealBackend::settingsRead(const SettingsFile &file, const Where &where)
{
    m_settingsRaw = file.raw;
    settings()->load(file.values, game::knownLocales(), file.unreadable);
    m_settingsLoaded = true;
    // A new region or language may name another build: ask again. An
    // answer already on its way is for the old ones and is dropped
    // (applyServer).
    connect(settings(), &Settings::changed, this, [this, region = file.values.region, locale = file.values.gameLocale]() mutable {
        const SettingsValues &now = settings()->values();
        if (now.region == region && now.gameLocale == locale)
            return;
        region = now.region;
        locale = now.gameLocale;
        m_available.reset();
        m_availableSeen = observe();
        if (!m_located)
            return;
        if (m_engineJobs.load() == 0 && installState() != InstallState::Installing && installState() != InstallState::Verifying &&
            gameState() == GameState::Stopped)
            startStatus(true, false);
        else
            refreshInstallState(false);
    });
    applyWhere(where);
    startReleaseWatch();
    startSelfInstall();
    startSelfUpdate();
}

// Updating Tavern itself (src/selfupdate/updater.h): the engine runs on
// this thread (its downloads do not block it), and the window follows its
// steps. A done update quits the window and starts the new Tavern once the
// event loop has ended.
void RealBackend::startSelfUpdate()
{
    if (!m_options.selfUpdate)
        return;
    const auto start = [this] {
        if (m_updater)
            return;
        selfupdate::UpdateSettings update;
        if (m_options.selfUpdateOrigins)
            update.origins = *m_options.selfUpdateOrigins;
        update.places = m_options.selfInstallPlaces.value_or(selfinstall::Places::fromEnvironment());
        update.running = m_options.selfInstallRunning.value_or(selfinstall::Running::fromProcess());
        update.workDirectory = m_options.selfUpdateWork;
        update.gameDirectory = m_locations.gameDirectory;
        update.busy = [this]() -> QString {
            if (gameState() != GameState::Stopped)
                return QStringLiteral("the game is running");
            if (installState() == InstallState::Installing || installState() == InstallState::Verifying)
                return QStringLiteral("the game is being installed or checked");
            return {};
        };
        m_updater = new selfupdate::Updater(update, this);
        TavernUpdate *shown = tavernUpdate();
        connect(m_updater, &selfupdate::Updater::stepChanged, this, [shown](selfupdate::Step step) {
            shown->setStep(step == selfupdate::Step::Checking      ? TavernUpdate::Step::Checking
                           : step == selfupdate::Step::Downloading ? TavernUpdate::Step::Downloading
                           : step == selfupdate::Step::Verifying   ? TavernUpdate::Step::Verifying
                                                                   : TavernUpdate::Step::Installing);
        });
        connect(m_updater, &selfupdate::Updater::progress, this,
                [shown](qint64 done, qint64 total, qint64 speed) { shown->setProgress(double(done), double(total), double(speed)); });
        connect(m_updater, &selfupdate::Updater::finished, this, [this, shown](const selfupdate::Outcome &outcome) {
            m_updater->deleteLater();
            m_updater = nullptr;
            switch (outcome.end) {
            case selfupdate::Outcome::End::Updated:
                m_restartProgram = outcome.program;
                shown->finished(TavernUpdate::Stage::Done);
                break;
            case selfupdate::Outcome::End::Cancelled:
                shown->finished(TavernUpdate::Stage::Cancelled);
                break;
            case selfupdate::Outcome::End::UpToDate:
            case selfupdate::Outcome::End::Manual:
                // The offer was for a release that is not newer any more
                // (or not this Tavern's to put in place): said as such.
                shown->finished(TavernUpdate::Stage::Failed, QStringLiteral("up-to-date"), outcome.sentence);
                break;
            case selfupdate::Outcome::End::Failed:
                shown->finished(TavernUpdate::Stage::Failed, outcome.kind,
                                outcome.detail.isEmpty() ? outcome.sentence : outcome.detail);
                break;
            }
        });
        m_updater->start();
    };
    const auto cancel = [this] {
        if (m_updater)
            m_updater->cancel();
    };
    tavernUpdate()->setWorker(start, cancel);
    connect(tavernUpdate(), &TavernUpdate::restartWanted, this, [this] {
        // The new Tavern starts after this one's loop has ended, so the two
        // never hold the login's callback or the settings at once.
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            if (m_restartProgram.isEmpty())
                return;
            const QString program = std::exchange(m_restartProgram, QString());
            if (m_options.restart) {
                m_options.restart(program);
                return;
            }
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            for (const char *name : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"})
                environment.remove(QString::fromLatin1(name));
            if (m_options.selfInstallRunning.value_or(selfinstall::Running::fromProcess()).extractAndRun)
                environment.insert(QStringLiteral("APPIMAGE_EXTRACT_AND_RUN"), QStringLiteral("1"));
            QProcess process;
            process.setProgram(program);
            process.setArguments(QCoreApplication::arguments().mid(1));
            process.setProcessEnvironment(environment);
            process.setStandardInputFile(QProcess::nullDevice());
            if (!process.startDetached())
                qWarning("tavern: could not start the updated Tavern %s: %s", qUtf8Printable(program), qUtf8Printable(process.errorString()));
        });
        QTimer::singleShot(m_options.restartDelay, qApp, &QCoreApplication::quit);
    });
}

// How this Tavern is installed (src/selfinstall), looked at on the file
// thread; installing and removing run there too, and the window hears
// the result.
void RealBackend::startSelfInstall()
{
    if (!m_options.selfInstall)
        return;
    const selfinstall::Places places = m_options.selfInstallPlaces.value_or(selfinstall::Places::fromEnvironment());
    const selfinstall::Running running = m_options.selfInstallRunning.value_or(selfinstall::Running::fromProcess());
    const auto facts = [](const selfinstall::Status &status) {
        ThisTavern::Facts facts;
        facts.kind = status.kind == selfinstall::Status::Kind::Package         ? ThisTavern::Kind::Package
                   : status.kind == selfinstall::Status::Kind::Source        ? ThisTavern::Kind::Source
                   : status.kind == selfinstall::Status::Kind::InstalledCopy ? ThisTavern::Kind::InstalledCopy
                                                                              : ThisTavern::Kind::File;
        facts.version = status.runningVersion;
        facts.runningPath = locations::shownPath(status.runningImage);
        if (status.copy == selfinstall::Status::Copy::Installed) {
            facts.installedPath = locations::shownPath(status.copyPath);
            facts.installedVersion = status.copyVersion;
        }
        facts.offer = status.offer == selfinstall::Status::Offer::Install  ? ThisTavern::Offer::Install
                    : status.offer == selfinstall::Status::Offer::Update ? ThisTavern::Offer::Update
                                                                          : ThisTavern::Offer::None;
        facts.commandAvailable = status.command && status.commandOnPath;
        facts.packageToo = !status.packageEntry.isEmpty();
        return facts;
    };
    postFile([this, places, running, facts] {
        const selfinstall::Status status = selfinstall::inspect(places, running);
        toWindow([this, status, facts] { thisTavern()->setFacts(facts(status)); });
    });
    thisTavern()->setWorker([this, places, running, facts](ThisTavern::Work work) {
        postFile([this, places, running, facts, work] {
            selfinstall::Options options;
            options.removeGame = work == ThisTavern::Work::RemovingWithGame;
            const selfinstall::Outcome outcome = work == ThisTavern::Work::Installing || work == ThisTavern::Work::Updating
                                                   ? selfinstall::install(places, running, options)
                                                   : selfinstall::uninstall(places, running, options);
            ThisTavern::Result result{outcome.ok, outcome.error, {}};
            for (const QString &path : outcome.leftAlone)
                result.leftAlone << locations::shownPath(path);
            toWindow([this, outcome, result, facts, work] {
                thisTavern()->setFacts(facts(outcome.status));
                thisTavern()->finished(work, result);
            });
        });
    });
}

void RealBackend::startReleaseWatch()
{
    if (!m_options.releaseChecks || m_releaseWatch)
        return;
    m_releaseWatch = std::make_unique<releasecheck::ReleaseWatch>(m_options.releaseWatch);
    // Not while the window downloads or checks the game.
    m_releaseWatch->setBusy([this] { return installState() == InstallState::Installing || installState() == InstallState::Verifying; });
    m_releaseWatch->setEnabled(settings()->tavernReleaseNotice());
    const auto show = [this] {
        const auto offered = m_releaseWatch->offered();
        setTavernRelease(true, offered ? offered->text() : QString(), m_releaseWatch->offeredPage());
    };
    connect(m_releaseWatch.get(), &releasecheck::ReleaseWatch::offeredChanged, this, show);
    connect(m_releaseWatch.get(), &releasecheck::ReleaseWatch::handCheckFinished, this,
            [this](const releasecheck::HandAnswer &answer) { showHandAnswer(answer); });
    connect(settings(), &Settings::changed, this, [this] { m_releaseWatch->setEnabled(settings()->tavernReleaseNotice()); });
    m_releaseWatch->start();
    show();
}

void RealBackend::openAddress(const QUrl &url)
{
    QDesktopServices::openUrl(url);
}

void RealBackend::tavernReleaseDismissed(const QString &)
{
    if (m_releaseWatch)
        m_releaseWatch->dismiss();
}

// "Check for Tavern updates" (releasewatch.h checkByHand): the engine's
// answer at once, or Checking until its request ends.
void RealBackend::startTavernCheck()
{
    if (!m_releaseWatch)
        return;
    if (const auto answer = m_releaseWatch->checkByHand())
        showHandAnswer(*answer);
    else
        setTavernCheck(TavernCheck::Asking);
}

void RealBackend::showHandAnswer(const releasecheck::HandAnswer &answer)
{
    using Kind = releasecheck::HandAnswer::Kind;
    switch (answer.kind) {
    case Kind::Newer:
        setTavernCheck(TavernCheck::Newer, answer.latest ? answer.latest->text() : QString());
        return;
    case Kind::Newest:
        setTavernCheck(TavernCheck::Newest);
        return;
    case Kind::Failed:
        setTavernCheck(TavernCheck::Failed);
        return;
    }
}

void RealBackend::applyWhere(const Where &where)
{
    const bool wasLocated = m_located;
    m_layout = where.layout;
    m_found = where.found;
    m_located = m_layout.chosen();
    using locations::Source;
    if (m_located) {
        m_locations.gameDirectory = m_layout.places.gameDirectory;
        m_locations.gameHome = m_layout.places.gameHome;
        m_locations.store = m_layout.places.store;
        m_locations.standIns = m_layout.standIns;
    }
    FolderState::Where shown;
    shown.firstRun = !m_located;
    shown.custom = m_layout.source == Source::Custom || m_layout.source == Source::Explicit;
    shown.current = m_layout.source == Source::Folder ? locations::shownPath(m_layout.folder)
                    : m_located                      ? locations::shownPath(m_layout.places.gameDirectory)
                                                     : QString();
    shown.proposed = where.proposed.isEmpty() ? QString() : locations::shownPath(where.proposed);
    // --folder: shown for this run only, and not moved from here.
    shown.temporary = !m_options.folder.isEmpty() && m_layout.source == Source::Folder;
    folder()->setWhere(shown);
    folder()->setFound(FolderState::Found{m_found.game || m_found.token, locations::shownPath(m_found.folder), m_found.version,
                                          m_found.token});
    // A move that waits for a disk, and a folder that is missing: shown, not
    // only logged.
    FolderState::Pending pending;
    if (m_layout.pendingMove) {
        pending.pending = true;
        pending.waitingFor = locations::shownPath(m_layout.pendingMove->waitingFor);
        pending.leftBehind = m_layout.pendingMove->leftBehind;
        pending.detail = m_layout.problem;
    }
    folder()->setPending(pending);
    folder()->setMissing(m_layout.missing && m_options.folder.isEmpty(), m_layout.missingReason);
    if (!where.problem.isEmpty())
        qInfo().noquote() << "folder:" << where.problem;
    if (!m_layout.problem.isEmpty())
        qInfo().noquote() << "folder:" << m_layout.problem;
    if (!m_located) {
        if (m_layout.source == Source::Unreadable || m_layout.source == Source::Moving)
            folder()->setFailure(m_layout.source == Source::Moving ? QStringLiteral("moving") : QStringLiteral("settings"), m_layout.problem);
        // The first run proposes a visible folder (an earlier install is
        // offered to keep where it is besides), checked at once.
        if (folder()->candidatePath().isEmpty() && !where.proposed.isEmpty())
            checkFolder(where.proposed, FolderState::Purpose::Choose);
        return;
    }
    startStatus(true, false);
    readGameLogs();
    if (!wasLocated)
        m_poll.start();
}

void RealBackend::startStatus(bool online, bool forPlay)
{
    const EngineSetup s = setup();
    const JobKind kind = forPlay ? JobKind::Operation : JobKind::Advisory;
    postEngine([this, s, online, forPlay](const CancelToken &token) {
        // What is on disk first, so the window knows at once; then the
        // network, which may take seconds.
        const quint64 seen = observe();
        const install::GameStatusReport local = install::checkGameStatus(s.status(false));
        if (!online) {
            toWindow([this, local, seen, forPlay] {
                applyDisk(local, seen);
                if (forPlay)
                    playChecked(std::nullopt);
            });
            return;
        }
        if (!forPlay)
            toWindow([this, local, seen] { applyDisk(local, seen); });
        const quint64 asked = observe();
        const VersionAnswer answer = askVersion(s.status(true), token);
        toWindow([this, local, seen, answer, asked, forPlay, region = s.values.region, locale = s.values.gameLocale] {
            if (forPlay)
                applyDisk(local, seen);
            applyServer(answer, asked, region, locale);
            if (forPlay) {
                playChecked(answer.cancelled ? std::optional<Error>(makeError(tavern::ErrorKind::Network, QStringLiteral("cancelled")))
                                             : answer.error);
            } else if (answer.cancelled && !m_closing) {
                // It gave way to an operation; asked again after it.
                startStatus(true, false);
            }
        });
    }, kind);
}

bool RealBackend::updateDue() const
{
    if (!m_diskState)
        return false;
    const SettingsValues &values = settings()->values();
    if (values.region != m_diskState->region || values.gameLocale != m_diskState->locale)
        return true;
    return m_available && m_available->buildConfig != m_diskState->buildConfig;
}

void RealBackend::applyDisk(const install::GameStatusReport &report, quint64 seen, bool operationEnded)
{
    // A reading taken before the one shown is older news: dropped, part by
    // part (the poll reads the token and the lock more often than the
    // install state is read).
    if (seen >= m_stateSeen) {
        m_stateSeen = seen;
        m_diskState = report.state;
        m_diskStateError = report.stateError;
    }
    refreshInstallState(operationEnded);
    pollAnswered(report.tokenPresent, report.loginRefused, report.lock, seen);
}

void RealBackend::applyServer(const VersionAnswer &answer, quint64 asked, const QString &region, const QString &locale)
{
    const SettingsValues &now = settings()->values();
    if (answer.available && asked >= m_availableSeen && now.region == region && now.gameLocale == locale) {
        m_available = answer.available;
        m_availableSeen = asked;
    }
    refreshInstallState(false);
    if (!answer.cancelled && !m_diskStateError.isEmpty() && errorKind() == ErrorKind::NoError)
        reportError(ErrorKind::Damaged, QStringLiteral("the install state cannot be read: %1").arg(m_diskStateError));
}

void RealBackend::refreshInstallState(bool operationEnded)
{
    setVersions(m_diskState ? m_diskState->version : QString(), m_available ? m_available->versionsName : QString());
    // While an install or verify runs, only its own end says how it went.
    if (!operationEnded && (installState() == InstallState::Installing || installState() == InstallState::Verifying))
        return;
    if (m_diskState)
        setInstallState(updateDue() ? InstallState::UpdateAvailable : InstallState::Installed);
    else if (!m_diskStateError.isEmpty())
        setInstallState(InstallState::Installed);
    else
        setInstallState(InstallState::NotInstalled);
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
    postEngine([this, given = s, thenPlay](const CancelToken &token) {
        EngineSetup s = given;
        // The build this install fetches is named by the patch service from
        // here on: newer than any answer asked before.
        const quint64 asked = observe();
        // Where the settings say now, under the lock.
        bool moved = false;
        std::optional<launch::LaunchFailure> refused;
        std::optional<launch::InstallLock> held = lockCurrentPlaces(s.locations, s.given, launch::LockPurpose::Install,
                                                                     QStringLiteral("tavern install"), moved, refused);
        if (moved) {
            const Where where = locate(s.given);
            toWindow([this, where] { applyWhere(where); });
        }
        install::InstallSettings settings = s.install();
        settings.cancel = &token;
        settings.lockHeld = held.has_value();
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
        const quint64 seen = observe();
        const install::GameStatusReport after = install::checkGameStatus(s.status(false));
        toWindow([this, after, seen, installed, asked, cancelled, kind, message, thenPlay] {
            // The install brought the newest build the servers named.
            if (installed && asked >= m_availableSeen) {
                m_available = installed;
                m_availableSeen = asked;
            }
            setProgress({});
            applyDisk(after, seen, true);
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
    postEngine([this, given = s](const CancelToken &token) {
        EngineSetup s = given;
        // Where the settings say now; a repair takes the lock itself
        // and makes nothing above the game directory.
        const locations::Layout now = locations::resolve(s.given, locations::NeedAll);
        if (now.chosen() && !samePlaces(s.locations, now.places)) {
            takePlaces(s.locations, now);
            const Where where = locate(s.given);
            toWindow([this, where] { applyWhere(where); });
        }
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
        const quint64 seen = observe();
        const install::GameStatusReport after = install::checkGameStatus(s.status(false));
        toWindow([this, after, seen, cancelled, kind, message] {
            setProgress({});
            applyDisk(after, seen, true);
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

void RealBackend::playChecked(const std::optional<Error> &versionError)
{
    if (m_stopRequested) {
        setGameState(GameState::Stopped);
        return;
    }
    if (versionError)
        qInfo().noquote() << "play: the newest version is not known, starting the installed one:" << versionError->message;
    if (updateDue()) {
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
    postEngine([this, given = s](const CancelToken &) {
        EngineSetup s = given;
        auto prepared = std::make_shared<Prepared>();
        const auto send = [this, prepared] { toWindow([this, prepared] { launchPrepared(prepared); }); };
        // Held from here to the end of the game, so nothing installs,
        // repairs or self-tests the folder under it and the options file
        // is written only while the game is not running; taken where the
        // settings say now.
        bool moved = false;
        std::optional<launch::LaunchFailure> refused;
        auto lock = lockCurrentPlaces(s.locations, s.given, launch::LockPurpose::Play, QStringLiteral("tavern (window)"), moved, refused);
        if (moved) {
            const Where where = locate(s.given);
            toWindow([this, where] { applyWhere(where); });
        }
        const QString gameDir = QDir::cleanPath(QDir(s.locations.gameDirectory).absolutePath());
        if (!lock) {
            const launch::LaunchFailure failure = refused.value_or(launch::LaunchFailure{launch::LaunchError::FileError,
                                                                                        QStringLiteral("the Tavern folder keeps changing; try again"), {}});
            prepared->errorKind = windowKind(failure.kind, failure.message);
            prepared->error = detailsOf(failure);
            return send();
        }
        prepared->lock = std::make_shared<launch::InstallLock>(std::move(*lock));
        const launch::PreflightReport report = launch::checkLaunchable(gameDir, launch::LaunchPurpose::Play);
        if (!report.launchable()) {
            QStringList lines;
            for (const launch::LaunchFailure &problem : report.problems)
                lines.append(detailsOf(problem));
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
            prepared->error = detailsOf(spec.failure());
            prepared->lock.reset();
            return send();
        }
        auto ready = launch::prepareGame(*spec);
        if (!ready) {
            prepared->errorKind = windowKind(ready.failure().kind, ready.failure().message);
            prepared->error = detailsOf(ready.failure());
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
        reportError(ErrorKind::Launch, detailsOf(failure));
    });
    if (auto started = m_process->start(); !started) {
        m_process.reset();
        m_lock.reset();
        setGameState(GameState::Stopped);
        reportError(windowKind(started.failure().kind, started.failure().message), detailsOf(started.failure()));
    }
}

void RealBackend::gameEnded(const launch::ExitReport &report)
{
    // The handle emitted this signal; it goes once the signal returns.
    m_process.release()->deleteLater();
    m_lock.reset();
    // A look at the lock taken while the game ran (it names this game) is
    // older than its end.
    m_lockSeen = observe();
    setGameState(GameState::Stopped);
    qInfo().noquote() << "play: the game" << launch::nameOf(report.outcome) << "after" << report.runtimeMs << "ms, status" << report.exitCode
                      << "signal" << report.signal;
    const bool crashed = report.outcome == launch::ExitReport::Outcome::Exited && report.signal != 0;
    if (report.outcome == launch::ExitReport::Outcome::FailedStart || crashed)
        reportError(ErrorKind::Launch, exitText(report));
    // Whether Battle.net took the saved login, and a copy of the game's
    // log (launch::afterGame, as `tavern launch` does), on the file thread.
    if (m_lastLaunch) {
        postFile([this, spec = *m_lastLaunch, report, record = m_loginRecord] {
            const launch::AfterGame after = launch::afterGame(spec, report, record);
            const quint64 seen = observe();
            const bool token = game::savedLogin(spec.workingDirectory).state == game::SavedLoginState::Saved;
            const bool refused = token && game::savedLoginRefused(record, spec.workingDirectory);
            toWindow([this, after, token, refused, seen] {
                qInfo().noquote() << "play: the game's login:"
                                  << game::nameOf(after.login)
                                         + (after.playerLog.copy.isEmpty() ? QString() : QStringLiteral("; its log kept as ") + after.playerLog.copy);
                for (const QString &problem : after.problems)
                    qInfo().noquote() << "play: after the game:" << problem;
                if (seen >= m_tokenSeen) {
                    m_tokenSeen = seen;
                    if (loginState() != LoginState::LoggingIn)
                        setLoginState(token ? LoginState::LoggedIn : LoginState::LoggedOut);
                    setLoginRefused(refused);
                }
            });
        });
    }
}

void RealBackend::stop()
{
    m_stopRequested = true;
    setGameState(GameState::Stopping);
    if (m_process && m_process->isRunning()) {
        m_process->stop(m_options.stopGrace);
    } else if (m_foreignGamePid > 0) {
        // A game another Tavern started: its own session, so its group,
        // through a reference to that one process. None: it has
        // just ended, which the next look at the lock shows.
        auto ref = launch::ProcessRef::open(m_foreignGamePid, m_foreignGameStart);
        if (ref) {
            m_foreignStop = std::make_shared<launch::ProcessRef>(std::move(*ref));
            m_foreignStop->signalGroup(SIGTERM);
            m_foreignKill.start(int(m_options.stopGrace.count()));
        }
    }
    // Otherwise the checks before the start are still running; their end
    // sees the request.
}

// ---- the lock and the token, every few seconds ----------------------------------

void RealBackend::poll()
{
    if (m_pollInFlight || !m_settingsLoaded || !m_located)
        return;
    m_pollInFlight = true;
    const QString gameDir = m_locations.gameDirectory;
    const bool followsSettings = m_layout.source == locations::Source::Folder && m_options.folder.isEmpty();
    const QString shown = m_layout.folder;
    const QString settingsPath = m_settingsPath;
    const locations::Overrides given = overrides();
    const bool waiting = m_layout.pendingMove.has_value() || m_layout.missing;
    const QString record = m_loginRecord;
    const QString home = m_locations.gameHome;
    postFile([this, gameDir, followsSettings, shown, settingsPath, given, waiting, record, home] {
        // A folder another Tavern moved meanwhile (`tavern folder --move`):
        // the settings name it now, and the window follows.
        std::optional<Where> where;
        if (followsSettings) {
            const locations::Saved saved = locations::readSaved(settingsPath);
            if (saved.unreadable.isEmpty() && !saved.move && saved.storeFrom.isEmpty() && !saved.folder.isEmpty() && saved.folder != shown)
                where = locate(given);
            // A move that waits for a disk, or a missing folder: looked at
            // again, so a disk plugged back in is noticed (and the move
            // finished) without a restart.
            else if (waiting)
                where = locate(given);
        }
        const quint64 seen = observe();
        const QString gameNow = where ? where->layout.places.gameDirectory : gameDir;
        const bool token = game::savedLogin(gameNow).state == game::SavedLoginState::Saved;
        const bool refused = token && game::savedLoginRefused(record, gameNow);
        const auto holder = launch::currentLockHolder(gameNow);
        const auto netLog = game::readNetLog(home);
        toWindow([this, token, refused, holder, seen, where, netLog, home] {
            m_pollInFlight = false;
            if (where && !folder()->moving() && m_engineJobs.load() == 0)
                applyWhere(*where);
            pollAnswered(token, refused, holder, seen);
            if (home == m_locations.gameHome)
                gameLogsAnswered(netLog ? int(netLog.value()) : -1, home, {});
        });
    });
}

void RealBackend::followSettingsNow()
{
    if (m_layout.source != locations::Source::Folder || !m_options.folder.isEmpty() || m_layout.derivedFromOldShape)
        return;
    const locations::Saved saved = locations::readSaved(m_settingsPath);
    if (saved.unreadable.isEmpty() && !saved.move && !saved.folder.isEmpty() && saved.folder != m_layout.folder)
        applyWhere(locate(overrides()));
}

void RealBackend::forgetForeignGame()
{
    m_foreignGamePid = 0;
    m_foreignGameStart.clear();
    m_foreignKill.stop();
    m_foreignStop.reset();
}

void RealBackend::pollAnswered(bool tokenPresent, bool loginRefused, const std::optional<launch::LockHolder> &holder, quint64 seen)
{
    if (seen >= m_tokenSeen) {
        m_tokenSeen = seen;
        if (loginState() != LoginState::LoggingIn)
            setLoginState(tokenPresent ? LoginState::LoggedIn : LoginState::LoggedOut);
        setLoginRefused(tokenPresent && loginRefused);
    }
    if (seen < m_lockSeen)
        return;
    m_lockSeen = seen;
    if (m_process || m_lock)
        return;
    // A game recorded in a lock this backend does not hold: started by a
    // Tavern that has quit, or by another one (the checks before our own
    // start hold the lock with no game recorded yet).
    const bool foreignGame = holder && holder->purpose == launch::LockPurpose::Play && holder->gamePid > 0;
    if (foreignGame && (gameState() == GameState::Stopped || m_foreignGamePid > 0)) {
        // Known by number and start time: the same number with another
        // start, or another number, is another game.
        const QString start = holder->gameStart.isEmpty() ? launch::processStartTime(holder->gamePid) : holder->gameStart;
        const bool same = holder->gamePid == m_foreignGamePid && (start.isEmpty() || m_foreignGameStart.isEmpty() || start == m_foreignGameStart);
        if (!same) {
            if (m_foreignGamePid > 0)
                qInfo().noquote() << "the game Tavern showed (pid" << m_foreignGamePid << ") has ended; another one runs";
            qInfo().noquote() << "the game is running already (pid" << holder->gamePid << "), started by" << holder->command;
            // A Stop asked for the earlier game is not this one's.
            forgetForeignGame();
            m_stopRequested = false;
            m_foreignGamePid = holder->gamePid;
            m_foreignGameStart = start;
            setGameState(GameState::Running);
        } else if (gameState() == GameState::Stopped) {
            setGameState(GameState::Running);
        }
    } else if (!foreignGame && m_foreignGamePid > 0) {
        forgetForeignGame();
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
    // The token is kept beside the game directory (tokenplace.h), so a login
    // before or during the first install ("You can log in while the
    // download runs") needs only the directory that will hold the game
    // directory; the game directory itself is left to the installer, which
    // links the token into it. Where the settings say now:
    // a folder moved by another Tavern is not made again empty.
    followSettingsNow();
    QDir().mkpath(QFileInfo(QDir::cleanPath(QDir(m_locations.gameDirectory).absolutePath())).absolutePath());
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
    // Logged in means a saved login that decrypts for this user, whatever
    // the login says (the answer of `tavern login --status`).
    const QString gameDir = m_locations.gameDirectory;
    postFile([this, gameDir, outcome, record = m_loginRecord] {
        const quint64 seen = observe();
        const bool token = game::savedLogin(gameDir).state == game::SavedLoginState::Saved;
        // A new login is another file: no longer the one the game refused.
        const bool refused = token && game::savedLoginRefused(record, gameDir);
        toWindow([this, token, refused, seen, outcome] {
            m_tokenSeen = std::max(m_tokenSeen, seen);
            setLoginState(token ? LoginState::LoggedIn : LoginState::LoggedOut);
            setLoginRefused(refused);
            // A failure the login's own view explained is not repeated.
            if (outcome.end == LoginOutcome::End::Failed && !outcome.explained)
                reportError(ErrorKind::Login, outcome.message);
        });
    });
}

void RealBackend::logOut()
{
    followSettingsNow();
    const QString gameDir = m_locations.gameDirectory;
    postFile([this, gameDir, record = m_loginRecord] {
        // Only a login Tavern saved, in a directory it recognises.
        const auto user = game::currentGameUser();
        QString error = user ? QString() : user.failure().message;
        if (user) {
            const auto removed = game::removeTokenFile(QDir::cleanPath(QDir(gameDir).absolutePath()), user.value().name());
            if (!removed)
                error = removed.failure().message;
        }
        const quint64 seen = observe();
        const bool token = game::savedLogin(gameDir).state == game::SavedLoginState::Saved;
        const bool refused = token && game::savedLoginRefused(record, gameDir);
        toWindow([this, token, refused, seen, error] {
            m_tokenSeen = std::max(m_tokenSeen, seen);
            setLoginState(token ? LoginState::LoggedIn : LoginState::LoggedOut);
            setLoginRefused(refused);
            if (!error.isEmpty())
                reportError(ErrorKind::FileAccess, error);
        });
    });
}

// ---- the game's logs -------------------------------------------------------------

void RealBackend::readGameLogs()
{
    if (!m_located)
        return;
    const QString home = m_locations.gameHome;
    postFile([this, home] {
        const auto state = game::readNetLog(home);
        toWindow([this, state, home] {
            gameLogsAnswered(state ? int(state.value()) : -1, home, state ? QString() : state.failure().message);
        });
    });
}

void RealBackend::gameLogsAnswered(int state, const QString &home, const QString &error)
{
    // An answer about a game home the window no longer shows is dropped.
    if (home != m_locations.gameHome || !m_located)
        return;
    NetLog shown = NetLog::Unknown;
    switch (state) {
    case int(game::NetLog::Off): shown = NetLog::Off; break;
    case int(game::NetLog::On): shown = NetLog::On; break;
    case int(game::NetLog::Foreign): shown = NetLog::Foreign; break;
    default: break;
    }
    const QString folder = game::gameLogsFolder(QDir::cleanPath(QDir(home).absolutePath()));
    setGameLogs(shown, folder, locations::shownPath(folder));
    if (!error.isEmpty())
        qInfo().noquote() << "the game's log settings:" << error;
}

void RealBackend::changeNetLog(bool on)
{
    const QString home = QDir::cleanPath(QDir(m_locations.gameHome).absolutePath());
    postFile([this, home, on, shownHome = m_locations.gameHome] {
        const auto state = game::setNetLog(home, on);
        toWindow([this, state, shownHome] {
            if (!state) {
                reportError(ErrorKind::FileAccess, state.failure().message);
                readGameLogs();
                return;
            }
            gameLogsAnswered(int(state.value()), shownHome, {});
        });
    });
}

void RealBackend::showLogsFolder()
{
    const QString folder = logsFolder();
    postFile([this, folder] {
        // Made when no game has run yet, as the game's start makes it.
        const auto made = game::makePrivateDirectories(folder);
        toWindow([this, folder, made] {
            if (!made)
                reportError(ErrorKind::FileAccess, made.failure().message);
            else
                openAddress(QUrl::fromLocalFile(folder));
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
        // Under the settings lock, with the keys that say where things are
        // as they are on disk (a move or another Tavern may have changed
        // them since this one read the file).
        QString error;
        if (const auto lock = locations::SettingsLock::take(path, &error)) {
            QJsonObject object = settingsObject(values, raw);
            locations::carryLocationKeys(path, object);
            error = writeSettingsObject(path, object);
        }
        toWindow([this, error] { settingsWritten(error); });
    });
}

// ---- the Tavern folder ------------------------------------------------------------

void RealBackend::checkFolder(const QString &path, FolderState::Purpose purpose)
{
    const QString asked = locations::absolutePath(path);
    folder()->setChecking(locations::shownPath(asked), asked, purpose);
    const locations::Layout layout = m_layout;
    const quint64 number = ++m_folderCheck;
    postFile([this, asked, purpose, layout, number] {
        locations::CheckContext context;
        context.purpose = purpose == FolderState::Purpose::Move ? locations::CheckContext::Purpose::Move
                                                                : locations::CheckContext::Purpose::Choose;
        context.currentFolder = layout.source == locations::Source::Folder ? layout.folder : QString();
        context.protectedPlaces = locations::protectedPlacesFor(layout);
        const locations::FolderCheck check = locations::checkFolder(asked, context);
        toWindow([this, check, purpose, number] {
            // A later look replaces an earlier one still on its way.
            if (number != m_folderCheck)
                return;
            folder()->setCheck(shownCheck(check), purpose);
        });
    });
}

void RealBackend::chooseFolder(const QString &path)
{
    // Another folder than an earlier install's: that install is kept first
    // and then moved there, so nothing is downloaded again.
    const QString asked = locations::absolutePath(path);
    if ((m_found.game || m_found.token) && asked != m_found.folder)
        runFolderJob(m_found.folder, true, asked);
    else
        runFolderJob(asked, false, {});
}

void RealBackend::keepEarlierInstall()
{
    runFolderJob(m_found.folder, true, {});
}

void RealBackend::moveFolder(const QString &path)
{
    // A folder given with --folder is this run's only; the saved one is not
    // the one shown, and neither is moved from here.
    if (!m_options.folder.isEmpty()) {
        folder()->setFailure(QStringLiteral("temporary-folder"),
                             QStringLiteral("this window was started with --folder %1, which is used for this run only; start Tavern "
                                            "without --folder to move the Tavern folder")
                                 .arg(m_options.folder));
        return;
    }
    runFolderJob({}, false, locations::absolutePath(path));
}

void RealBackend::cancelFolderMove()
{
    // Straight to the copy, which looks at it between its chunks;
    // the job's token too, for the steps around the copy.
    if (m_folderStop)
        m_folderStop->store(true);
    cancelEngine();
}

void RealBackend::forgetFolderMove()
{
    folder()->setMoving(true, false);
    const QString settingsPath = m_settingsPath;
    const locations::Overrides given = overrides();
    postEngine([this, settingsPath, given](const CancelToken &) {
        const locations::ForgetOutcome outcome = locations::forgetMove(settingsPath);
        if (outcome.forgotten)
            qInfo().noquote() << "folder: the unfinished move is forgotten; left behind:" << outcome.leftBehind;
        const Where where = locate(given);
        toWindow([this, outcome, where] {
            folder()->setMoving(false, false);
            if (!outcome.ok)
                folder()->setFailure(outcome.kind, outcome.error);
            applyWhere(where);
        });
    });
}

void RealBackend::findMissingFolder(const QString &path)
{
    runFolderJob(locations::absolutePath(path), false, {});
}

void RealBackend::replaceMissingFolder(const QString &path)
{
    runFolderJob(locations::absolutePath(path), false, {}, true);
}

void RealBackend::runFolderJob(const QString &chosen, bool keepFound, const QString &moveTo, bool replace)
{
    Q_UNUSED(keepFound);
    folder()->setMoved(false);
    folder()->setMoving(true, false);
    const QString settingsPath = m_settingsPath;
    const locations::Overrides given = overrides();
    // The folder shown and confirmed is the one moved.
    const QString shown = m_layout.source == locations::Source::Folder ? m_layout.folder : QString();
    m_folderStop = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> stop = m_folderStop;
    postEngine([this, chosen, moveTo, settingsPath, given, shown, stop, replace](const CancelToken &token) {
        QString kind, error, note, movedFrom;
        QStringList kept;
        bool moved = false;
        // Starting over with a folder its check refused: said as any check
        // is, with the new subfolder it suggests.
        std::optional<locations::FolderCheck> refused;
        if (!chosen.isEmpty()) {
            const locations::ChoiceOutcome outcome = locations::chooseFolder(settingsPath, chosen, true, {}, {}, replace);
            if (!outcome.ok) {
                kind = outcome.kind;
                error = outcome.error;
                if (replace && outcome.check.refusal != locations::Finding::None)
                    refused = outcome.check;
            } else if (!outcome.error.isEmpty()) {
                qInfo().noquote() << "folder:" << outcome.error;
            }
        }
        if (error.isEmpty() && !moveTo.isEmpty()) {
            locations::MoveRequest request;
            request.settingsPath = settingsPath;
            request.to = moveTo;
            request.command = QStringLiteral("tavern (window)");
            request.cancel = &token;
            request.stop = stop.get();
            if (chosen.isEmpty())
                request.expectedFrom = shown;
            QElapsedTimer clock;
            clock.start();
            qint64 last = -1000;
            request.onProgress = [this, &clock, &last](const locations::MoveProgress &progress) {
                const qint64 now = clock.elapsed();
                const bool stageEnd = progress.bytesTotal > 0 && progress.bytesDone >= progress.bytesTotal;
                if (now - last < 200 && !stageEnd && progress.stage != locations::MoveProgress::Stage::Removing)
                    return;
                last = now;
                const auto stage = FolderState::MoveStage(int(progress.stage));
                const bool copies = progress.stage == locations::MoveProgress::Stage::Copying
                                 || progress.stage == locations::MoveProgress::Stage::Comparing;
                toWindow([this, stage, copies, done = double(progress.bytesDone), total = double(progress.bytesTotal)] {
                    if (copies && !folder()->moveCopies())
                        folder()->setMoving(true, true);
                    folder()->setMoveProgress(stage, done, total);
                });
            };
            const locations::MoveOutcome outcome = locations::moveFolder(request);
            if (outcome.cancelled) {
                kind = QStringLiteral("cancelled");
            } else if (!outcome.ok) {
                kind = outcome.kind;
                error = outcome.error;
            } else {
                moved = true;
                note = outcome.error;
                kept = outcome.kept;
                movedFrom = locations::shownPath(outcome.from);
                if (!outcome.error.isEmpty())
                    qInfo().noquote() << "folder:" << outcome.error;
            }
        }
        const Where where = locate(given);
        toWindow([this, kind, error, moved, note, kept, movedFrom, where, refused] {
            folder()->setMoving(false, false);
            if (refused)
                folder()->setCheck(shownCheck(*refused), FolderState::Purpose::Replace);
            if (!kind.isEmpty() && kind != QLatin1String("cancelled"))
                folder()->setFailure(kind, error);
            if (moved)
                folder()->setMoved(true, note, kept, movedFrom);
            applyWhere(where);
        });
    });
}

} // namespace tavern::app
