// SPDX-License-Identifier: GPL-3.0-or-later
// The real backend (src/app/realbackend.h), offline: the synthetic builds of tests/synthetic served by the local test
// server of tests/net with a fake Unity release API and package (tests/unity),
// whose Linux player is a small shell script standing in for the game. The
// script records what it was started with (its environment, its arguments,
// the game's options file) into the game's own home, then runs until it is
// stopped, or fails at once when FAKE_GAME=fail.
//
// Every check is made from outside the backend: the files on disk (MD5s of
// the installed files, the settings file, the options file the game saw),
// the server's request log, the process table, and the real window (Main.qml)
// for the first journey, driven by its buttons.

#include "backend.h"
#include "canceltoken.h"
#include "fakesite.h"
#include "gamelogs.h"
#include "gameoptions.h"
#include "installlock.h"
#include "installstate.h"
#include "loginlibrary.h"
#include "foldermove.h"
#include "places.h"
#include "realbackend.h"
#include "resolver.h"
#include "space.h"
#include "standins.h"
#include "settingsfile.h"
#include "releasewatch.h"
#include "syntheticbuild.h"
#include "tavernrelease.h"
#include "tavernupdate.h"
#include "updater.h"
#include "version.h"
#include "selfinstall.h"
#include "testpackages.h"
#include "testserver.h"
#include "theme.h"
#include "logincallback.h"
#include "preflight.h"
#include "tokenfile.h"
#include "tokenplace.h"
#include "translator.h"
#include "weblogin.h"
#include "window.h"

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDirIterator>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QScopeGuard>
#include <QtTest>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace tavern;
using namespace tavern::test;
using tavern::app::Backend;
using tavern::app::RealBackend;
using tavern::app::Settings;
using tavern::app::SettingsValues;

namespace {

constexpr char unityVersion[] = "6000.3.11f1";

// The login library, loaded by main() before the application, as the
// program does (src/login/loginbridge.h).
app::LoginLibrary *loginLibrary = nullptr;

// Stands in for the system browser: every address the login hands to the
// desktop is recorded, none is opened.
class BrowserRecorder : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls.append(url); }
};

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QString md5Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());
}

// Why /dev/shm cannot be the second file system a move copies across
// (empty when it can): it must be there, writable, and another file system
// than the test's own folders. A container gives it 64 MB by default, so a
// test puts no more than a few megabytes there.
QString noSecondFileSystem()
{
    struct stat tmp{}, shm{};
    if (::stat("/dev/shm", &shm) != 0 || !QFileInfo(QStringLiteral("/dev/shm")).isWritable())
        return QStringLiteral("no writable /dev/shm here to move a folder from");
    if (::stat(QFile::encodeName(QDir::tempPath()).constData(), &tmp) == 0 && tmp.st_dev == shm.st_dev)
        return QStringLiteral("/dev/shm and %1 are one file system here, so a move would not copy").arg(QDir::tempPath());
    return {};
}

bool processAlive(qint64 pid)
{
    return pid > 0 && ::kill(pid_t(pid), 0) == 0;
}

// The state letter of /proc/<pid>/stat ('Z' for a zombie), read here
// independently of src/launch; 0 when the process is gone.
char processState(qint64 pid)
{
    const QByteArray line = readFile(QStringLiteral("/proc/%1/stat").arg(pid));
    const qsizetype close = line.lastIndexOf(')');
    return close >= 0 && close + 2 < line.size() ? line.at(close + 2) : '\0';
}

// Field 22 of /proc/<pid>/stat, the start time.
QByteArray processStart(qint64 pid)
{
    const QByteArray line = readFile(QStringLiteral("/proc/%1/stat").arg(pid));
    const qsizetype close = line.lastIndexOf(')');
    const QList<QByteArray> fields = close >= 0 ? line.mid(close + 2).split(' ') : QList<QByteArray>();
    return fields.size() > 19 ? fields.at(19) : QByteArray();
}

// The lock record another Tavern leaves for a game it started and then quit
// (src/launch/installlock.h), put in place in one rename.
bool writeLockRecord(const QString &gameDir, qint64 gamePid)
{
    const QJsonObject record{{"pid", 999999}, {"purpose", "play"}, {"command", "another tavern"},
                             {"since", "2026-11-29T00:00:00Z"}, {"gamePid", gamePid},
                             {"gameStart", QString::fromLatin1(processStart(gamePid))}};
    const QString path = launch::lockPathOf(gameDir);
    return writeFile(path + ".new", QJsonDocument(record).toJson(QJsonDocument::Compact) + "\n")
        && ::rename(QFile::encodeName(path + ".new").constData(), QFile::encodeName(path).constData()) == 0;
}

net::Settings quick()
{
    using namespace std::chrono_literals;
    net::Settings settings;
    settings.parallel = 4;
    settings.connectTimeout = 2000ms;
    settings.stallTimeout = 2000ms;
    settings.retries = 1;
    settings.retryDelay = 10ms;
    settings.maxRetryDelay = 20ms;
    settings.retryJitter = 0;
    settings.progressInterval = 0ms;
    return settings;
}

// The game: records how it was started, then stays up (or fails at once,
// or, with FAKE_GAME=stubborn, ignores SIGTERM as a hung game would).
// Another process (the test) reads the record while the game runs, so every
// file is written under a temporary name and renamed when complete, and
// "ready" (the game's process id) comes last: a reader that waits for
// "ready" sees complete files of this start. The pause before the options
// keeps a reader that took a file's mere existence for its contents failing
// every time instead of now and then.
const QByteArray fakeGame = R"(#!/bin/sh
[ "$FAKE_GAME" = stubborn ] && trap '' TERM
out="$HOME/fake-game"
mkdir -p "$out"
env | sort > "$out/env.tmp" && mv -f "$out/env.tmp" "$out/env"
printf '%s\n' "$0" "$@" > "$out/args.tmp" && mv -f "$out/args.tmp" "$out/args"
{ sleep 0.3; cat "$HOME/Library/Preferences/Blizzard/Hearthstone/options.txt" 2>/dev/null; } > "$out/options.tmp"
mv -f "$out/options.tmp" "$out/options"
echo $$ > "$out/ready.tmp" && mv -f "$out/ready.tmp" "$out/ready"
if [ "$FAKE_GAME" = fail ]; then
    echo "fake game: failing at once"
    exit 3
fi
# A run that ends by itself after its login: the game's Login.log (in its
# working directory, as the game writes it) says the saved login was
# refused or taken, and Unity's Player.log is written where it goes.
if [ "$FAKE_GAME" = refused ] || [ "$FAKE_GAME" = accepted ]; then
    d=Logs/Hearthstone_$(date +%Y_%m_%d_%H_%M_%S)
    mkdir -p "$d"
    if [ "$FAKE_GAME" = refused ]; then
        printf 'I 17:51:21.6 Beginning processing login challenges\nI 17:51:22.6 LoginService LoginService.UpdateStatus:Success\nI 17:51:22.8 Multiple attempts likely failed with same auth token, clearing authentication data\nE 17:51:22.9 Failed to get token to respond to login challenge\n' > "$d/Login.log"
    else
        printf 'I 17:51:21.6 Beginning processing login challenges\nI 17:51:22.6 LoginService LoginService.UpdateStatus:Success\nI 17:51:22.8 We are now logged in, stopping processing challenges\n' > "$d/Login.log"
    fi
    p="$XDG_CONFIG_HOME/unity3d/Blizzard Entertainment/Hearthstone"
    mkdir -p "$p" && echo "fake game: its player log" > "$p/Player.log"
    sleep 2
    exit 0
fi
echo "fake game: running"
if [ "$FAKE_GAME" = stubborn ]; then
    while :; do sleep 1; done
fi
exec sleep 120
)";

QList<CpioItem> gamePlayerItems()
{
    QList<CpioItem> items = playerItems("G");
    for (CpioItem &item : items) {
        if (item.name == "./Variations/linux64_player_nondevelopment_mono/LinuxPlayer")
            item.data = fakeGame;
        if (item.name == "./Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config")
            item.data = "<?xml version=\"1.0\"?>\n<configuration>\n</configuration>\n";
    }
    return items;
}

const QString &standIns()
{
    static const QString dir = [] {
        const QString found = builtStandIns();
        if (found.isEmpty())
            qFatal("no built stand-ins: run bin/build (it makes <build>/stubs) or set TAVERN_STUBS_DIR");
        return found;
    }();
    return dir;
}

QList<SyntheticFile> firstFiles()
{
    const auto covered = coveredImport(standIns());
    if (!covered)
        qFatal("the built stand-ins export nothing");
    return {
        {"Hearthstone.app/Contents/Resources/Data/globalgamemanagers", serializedFile(unityVersion, 3000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll", managedAssembly({*covered}, 20000)},
        {"Hearthstone.app/Contents/Resources/PlayerIcon.icns", icnsWith(QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray(300, 'p'))},
        {"Data/OSX/cards0.unity3d", randomBytes(400000, 3)},
        {"Data/OSX/cards1.unity3d", randomBytes(70000, 4)},
        {"Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", {"OSX", "enUS", "Production"}, true},
    };
}

QList<SyntheticFile> secondFiles()
{
    QList<SyntheticFile> files = firstFiles();
    files[4].content = randomBytes(90000, 40);
    files.append({"Data/OSX/new.unity3d", randomBytes(60000, 41)});
    return files;
}

// One test's world: the server with both builds ready, a temporary root
// holding everything a user's Tavern would write.
struct World {
    TestServer server;
    QTemporaryDir root;
    SyntheticBuild first;
    SyntheticBuild second;

    World()
    {
        if (!server.listen() || !root.isValid())
            qFatal("no test server or temporary directory");
        first = makeBuild(firstFiles(), QStringLiteral("1.0.0.100"), 100);
        second = makeBuild(secondFiles(), QStringLiteral("1.0.1.101"), 101, &first);
        serveBuild(server, first);
        const QByteArray package = playerPackage(gamePlayerItems());
        const QByteArray packagePath =
            "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-" + QByteArray(unityVersion) + ".pkg";
        server.route("/unity/editor/release/v1/releases?version=" + QByteArray(unityVersion),
                     Script{200, apiAnswer(QLatin1String(unityVersion), server.base().toString() + QString::fromLatin1(packagePath),
                                           package.size(), QCryptographicHash::hash(package, QCryptographicHash::Md5))});
        server.route(packagePath, Script{200, package});
    }

    QString game() const { return root.filePath(QStringLiteral("data/tavern/hearthstone")); }
    QString home() const { return root.filePath(QStringLiteral("data/tavern/game-home")); }
    QString settingsPath() const { return root.filePath(QStringLiteral("config/tavern/settings.json")); }
    QString record() const { return home() + QStringLiteral("/fake-game"); }

    // Before a start: the previous start's record goes, so the next one
    // read is this start's.
    void forgetRecord() const { QDir(record()).removeRecursively(); }
    // Waits for the record of the start that followed forgetRecord(): its
    // last file, "ready", is there.
    bool recordReady() const
    {
        QElapsedTimer clock;
        clock.start();
        while (!QFileInfo::exists(record() + QStringLiteral("/ready")) && clock.elapsed() < 20000)
            QTest::qWait(20);
        return QFileInfo::exists(record() + QStringLiteral("/ready"));
    }

    RealBackend::Options options() const
    {
        RealBackend::Options options;
        options.settingsPath = settingsPath();
        options.locations.gameDirectory = game();
        options.locations.store = root.filePath(QStringLiteral("cache/store"));
        options.locations.gameHome = home();
        options.locations.standIns = standIns();
        options.patchService = {server.base()};
        options.cdnMirrors = {server.base()};
        options.unityApi = server.base();
        options.unityAllowHttp = true;
        options.network = quick();
        options.checkNetwork = quick();
        options.earlyExitMs = 1500;
        options.stopGrace = std::chrono::milliseconds(2000);
        options.pollMs = 100;
        options.loginRecord = root.filePath(QStringLiteral("state/tavern/game-login.json"));
        return options;
    }

    std::unique_ptr<RealBackend> backend() const
    {
        auto made = std::make_unique<RealBackend>(options());
        made->begin();
        return made;
    }

    // A saved login, made as a login saves it (src/game writeTokenFile: a
    // made-up token encrypted for this user, beside the game directory, the
    // link in it when it is there), so that logout recognises it as
    // Tavern's.
    bool logIn() const
    {
        auto user = game::currentGameUser();
        auto token = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-WINDOW-TOKEN");
        if (!user || !token)
            return false;
        auto profile = game::makeGameProfile(game(), home(), user.value());
        QDir().mkpath(QFileInfo(game()).absolutePath());
        return profile && game::writeTokenFile(profile.value(), token.value()).ok();
    }

    void failPatchService()
    {
        server.route("/hsb/versions", Script{.status = 503});
    }
};

bool hasKind(const QList<Backend::InstallState> &seen, Backend::InstallState state)
{
    return seen.contains(state);
}

// Waits until the backend is done with its jobs.
bool settled(RealBackend &backend)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 20000) {
        QTest::qWait(20);
        if (backend.installState() != Backend::InstallState::Unknown && backend.installState() != Backend::InstallState::Installing &&
            backend.installState() != Backend::InstallState::Verifying &&
            (backend.gameState() == Backend::GameState::Stopped || backend.gameState() == Backend::GameState::Running))
            return true;
    }
    return false;
}

void stopGame(RealBackend &backend)
{
    QVERIFY(backend.run(Backend::Action::Stop));
    QTRY_COMPARE_WITH_TIMEOUT(backend.gameState(), Backend::GameState::Stopped, 10000);
}

// The real window on a backend, offscreen, reading nothing of the user's.
struct Window {
    QTemporaryDir dir;
    std::unique_ptr<app::Theme> theme;
    std::unique_ptr<app::Translator> translator;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> object;
    QQuickWindow *window = nullptr;

    bool load(Backend &backend)
    {
        writeFile(dir.path() + "/language", "en\n");
        QDir().mkpath(dir.path() + "/current");
        theme = std::make_unique<app::Theme>(dir.path() + "/current");
        translator = std::make_unique<app::Translator>(dir.path() + "/language");
        engine = std::make_unique<QQmlEngine>();
        app::prepareEngine(*engine, backend, *theme, *translator);
        QQmlComponent component(engine.get(), QUrl(app::mainQmlUrl));
        object.reset(component.create());
        window = qobject_cast<QQuickWindow *>(object.get());
        if (!window)
            qWarning().noquote() << component.errorString();
        return window && QTest::qWaitForWindowExposed(window);
    }
    ~Window()
    {
        object.reset();
        engine.reset();
    }
    QQuickItem *item(const char *name) const
    {
        QList<QQuickItem *> pending{window->contentItem()};
        while (!pending.isEmpty()) {
            QQuickItem *next = pending.takeLast();
            if (next->objectName() == QLatin1String(name))
                return next;
            pending.append(next->childItems());
        }
        return nullptr;
    }
    QString text(const char *name) const
    {
        QQuickItem *found = item(name);
        return found ? found->property("text").toString() : QStringLiteral("<no %1>").arg(QLatin1String(name));
    }
    void click(const char *name)
    {
        QTest::qWait(30);
        QQuickItem *target = item(name);
        QVERIFY2(target, name);
        const QPointF centre = target->mapToScene(QPointF(target->width() / 2, target->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, centre.toPoint());
    }
};

} // namespace

namespace {

// A fake user for one test: HOME and XDG in the world's temporary root,
// nothing named explicitly but the settings file and the stand-ins. Every
// disk has plenty of room (foldercheck.h, TAVERN_TEST_FREE_BYTES), whatever
// this machine has free.
struct FakeHome {
    QHash<QByteArray, QByteArray> saved;
    explicit FakeHome(const QString &root)
    {
        for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TAVERN_TEST_FREE_BYTES"})
            saved.insert(name, qgetenv(name));
        qputenv("TAVERN_TEST_FREE_BYTES", "1000000000000");
        QDir().mkpath(root + "/home");
        qputenv("HOME", QFile::encodeName(root + "/home"));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(root + "/home/.config"));
        qputenv("XDG_DATA_HOME", QFile::encodeName(root + "/home/.local/share"));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(root + "/home/.cache"));
        qputenv("XDG_STATE_HOME", QFile::encodeName(root + "/home/.local/state"));
    }
    ~FakeHome()
    {
        for (auto it = saved.cbegin(); it != saved.cend(); ++it)
            it.value().isNull() ? qunsetenv(it.key().constData()) : qputenv(it.key().constData(), it.value());
    }
};

// Build 1.0.1.102: the second build, whose Assembly-CSharp.dll also
// imports `function` from the covered module (a function no stand-in has).
SyntheticBuild importingBuild(World &world, const QByteArray &function)
{
    const auto covered = coveredImport(standIns());
    QList<SyntheticFile> files = secondFiles();
    for (SyntheticFile &file : files)
        if (file.path == "Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll")
            file.content = managedAssembly({*covered, {covered->module, function}}, 20100);
    return makeBuild(files, QStringLiteral("1.0.1.102"), 102, &world.first);
}

RealBackend::Options folderOptions(const World &world)
{
    RealBackend::Options options = world.options();
    options.locations = {};
    options.locations.standIns = standIns();
    options.settingsPath.clear();
    return options;
}

} // namespace

class RealBackendTests : public QObject {
    Q_OBJECT

private slots:
    // The whole way through the real window: install, check the files,
    // an update appearing, installed before Play, the game started with the
    // settings, stopped again.
    void fromInstallToPlayThroughTheWindow()
    {
        World world;
        auto backend = world.backend();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        // The start-up check asked the patch service.
        QTRY_COMPARE_WITH_TIMEOUT(backend->availableVersion(), QString("1.0.0.100"), 10000);
        QCOMPARE(window.text("headline"), QString("Welcome to Tavern"));
        QCOMPARE(window.text("primaryButton"), QString("Install"));

        // Install with the window's own button; the progress reaches it.
        QList<double> fractions;
        connect(backend.get(), &Backend::progressChanged, this, [&] { fractions.append(backend->fraction()); });
        window.click("primaryButton");
        QTRY_COMPARE(backend->installState(), Backend::InstallState::Installing);
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QCOMPARE(backend->installedVersion(), QString("1.0.0.100"));
        QVERIFY2(std::any_of(fractions.begin(), fractions.end(), [](double f) { return f > 0; }), "no progress reached the window");
        for (const SyntheticFile &file : world.first.files)
            if (file.path.startsWith("Data/"))
                QCOMPARE(md5Hex(readFile(world.game() + "/" + QString::fromUtf8(file.path))), md5Hex(file.content));
        QTRY_COMPARE(window.text("headline"), QString("Log in to play"));

        // A damaged file, found and repaired by "Check files".
        const QString damaged = world.game() + "/Data/OSX/cards1.unity3d";
        QByteArray bytes = readFile(damaged);
        bytes[100] = char(bytes[100] ^ 0x55);
        QVERIFY(QFile::remove(damaged));
        QVERIFY(writeFile(damaged, bytes));
        QList<Backend::ProgressStage> stages;
        connect(backend.get(), &Backend::progressChanged, this, [&] { stages.append(backend->progressStage()); });
        QVERIFY(backend->run(Backend::Action::Verify));
        QCOMPARE(backend->installState(), Backend::InstallState::Verifying);
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        // The check's progress reached the window, files compared
        // by size and time, then the changed one read.
        QVERIFY(stages.contains(Backend::ProgressStage::Checking));
        QVERIFY(stages.contains(Backend::ProgressStage::Hashing));
        QCOMPARE(md5Hex(readFile(damaged)), md5Hex(world.first.files[4].content));

        // A login saved elsewhere shows up by itself.
        QVERIFY(world.logIn());
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
        QTRY_COMPARE(window.text("primaryButton"), QString("Play"));

        // The start's settings.
        Settings &settings = *backend->settings();
        QVERIFY(settings.change(Settings::Field::CommandPrefix, "env TAVERN_PREFIXED=yes").ok());
        QVERIFY(settings.change(Settings::Field::Environment, "# the fake game's mode\nFAKE_GAME=run\nEXTRA_ONE=1").ok());
        QVERIFY(settings.change(Settings::Field::GraphicsQuality, int(SettingsValues::GraphicsQuality::Medium)).ok());
        QVERIFY(settings.change(Settings::Field::FrameRateLimit, 60).ok());
        QVERIFY(settings.change(Settings::Field::VSync, false).ok());
        QTRY_COMPARE(settings.saveCount(), 5);

        // An update appears after the start-up check; Play installs it first,
        // then starts the game.
        serveBuild(world.server, world.second);
        QList<Backend::InstallState> seen;
        connect(backend.get(), &Backend::stateChanged, this, [&] { seen.append(backend->installState()); });
        world.forgetRecord();
        window.click("primaryButton");
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 30000);
        QVERIFY2(hasKind(seen, Backend::InstallState::Installing), "Play did not install the update first");
        QCOMPARE(backend->installedVersion(), QString("1.0.1.101"));
        QCOMPARE(md5Hex(readFile(world.game() + "/Data/OSX/new.unity3d")), md5Hex(world.second.files.last().content));
        QTRY_COMPARE(window.text("headline"), QString("Hearthstone is running"));

        QVERIFY(world.recordReady());
        // A line of its own each, the first one too (env prints in no
        // fixed order).
        const QByteArray env = "\n" + readFile(world.record() + "/env");
        QVERIFY2(env.contains("\nTAVERN_PREFIXED=yes\n"), env.constData());
        QVERIFY(env.contains("\nEXTRA_ONE=1\n"));
        QVERIFY(env.contains("\nFAKE_GAME=run\n"));
        QVERIFY(env.contains("\nHOME=" + world.home().toUtf8() + "\n"));
        const QByteArray options = readFile(world.record() + "/options");
        QVERIFY2(options.contains("graphicsquality=1\n"), options.constData());
        QVERIFY(options.contains("targetframerate=60\n"));
        QVERIFY(options.contains("vsync=0\n"));
        // The game runs under the game directory's lock.
        const auto holder = launch::currentLockHolder(world.game());
        QVERIFY(holder);
        QCOMPARE(holder->purpose, launch::LockPurpose::Play);
        QCOMPARE(holder->gamePid, backend->gameProcessId());

        window.click("primaryButton");
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Stopped, 10000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QTRY_VERIFY(!launch::currentLockHolder(world.game()));
    }

    // A game update that imports a function the stand-ins lack: Tavern
    // answers it by default, the update and the game go on, and the window
    // shows nothing about it.
    void aGameUpdateWithANewImportGoesOn()
    {
        World world;
        {
            auto first = world.backend();
            QTRY_COMPARE_WITH_TIMEOUT(first->installState(), Backend::InstallState::NotInstalled, 10000);
            QVERIFY(first->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(first->installState(), Backend::InstallState::Installed, 20000);
            QCOMPARE(first->errorKind(), Backend::ErrorKind::NoError);
            QTRY_VERIFY(first->idle());
        }
        // The next start finds the update.
        serveBuild(world.server, importingBuild(world, "TavernNewFunction"));
        auto backend = world.backend();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::UpdateAvailable, 10000);
        QVERIFY(backend->run(Backend::Action::Update));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installedVersion(), QString("1.0.1.102"), 20000);
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QVERIFY(!window.item("errorPanel")->isVisible());
        const auto record = launch::readStandInMarker(world.game());
        QVERIFY(record.ok());
        QCOMPARE(int(record->defaults.size()), 1);
        QCOMPARE(record->defaults.front().function, QString("TavernNewFunction"));
        QVERIFY(launch::checkLaunchable(world.game(), launch::LaunchPurpose::SelfTest).launchable());
    }

    // When this Tavern truly cannot install the game's version (here a
    // set of stand-ins without default answers): one plain sentence, a
    // button to the releases page, and no command in the details.
    void aGameThisTavernCannotServeAsksForANewerOne()
    {
        World world;
        QTemporaryDir copy;
        QProcess cp;
        cp.start(QStringLiteral("cp"), {QStringLiteral("-a"), standIns() + QStringLiteral("/."), copy.path()});
        QVERIFY(cp.waitForFinished(10000) && cp.exitCode() == 0);
        const QString manifestPath = copy.filePath(QStringLiteral("manifest.json"));
        QJsonObject manifest = QJsonDocument::fromJson(readFile(manifestPath)).object();
        manifest.remove(QStringLiteral("defaults"));
        QVERIFY(writeFile(manifestPath, QJsonDocument(manifest).toJson()));
        const auto start = [&] {
            RealBackend::Options options = world.options();
            options.locations.standIns = copy.path();
            auto made = std::make_unique<RealBackend>(std::move(options));
            made->begin();
            return made;
        };
        {
            auto first = start();
            QTRY_COMPARE_WITH_TIMEOUT(first->installState(), Backend::InstallState::NotInstalled, 10000);
            QVERIFY(first->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(first->installState(), Backend::InstallState::Installed, 20000);
            QTRY_VERIFY(first->idle());
        }
        serveBuild(world.server, importingBuild(world, "TavernNewFunction"));
        auto backend = start();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::UpdateAvailable, 10000);
        QVERIFY(backend->run(Backend::Action::Update));
        QTRY_COMPARE_WITH_TIMEOUT(backend->errorKind(), Backend::ErrorKind::Unsupported, 20000);
        QCOMPARE(backend->installedVersion(), QString("1.0.0.100"));
        QTRY_VERIFY(window.item("errorPanel")->isVisible());
        QCOMPARE(window.text("errorTitle"), QString("This game version needs a newer Tavern."));
        QCOMPARE(window.text("errorAdvice"), QString("Your installed game was not changed."));
        QVERIFY(window.item("errorFixButton")->isVisible());
        QCOMPARE(window.text("errorFixButton"), QString("Get the newer Tavern"));
        // The details name the function, never a command.
        const QString details = backend->errorMessage();
        QVERIFY2(details.contains("TavernNewFunction"), qPrintable(details));
        for (const char *command : {"stubs/build", "--game-dir", "--stand-ins", "tavern install", "tavern verify"})
            QVERIFY2(!details.contains(QLatin1String(command)), qPrintable(details));
        // The button opens the releases page (recorded, not opened).
        BrowserRecorder browser;
        QDesktopServices::setUrlHandler(QStringLiteral("https"), &browser, "open");
        const auto unset = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });
        window.click("errorFixButton");
        QTRY_COMPARE(browser.urls.size(), 1);
        QCOMPARE(browser.urls.front().toString(), releasecheck::builtInProject().page.toString() + "/releases/latest");
    }

    // A server that cannot be reached is a Network error the window offers
    // to try again; trying again after the network is back installs.
    void aNetworkFailureIsShownWithRetry()
    {
        World world;
        world.failPatchService();
        auto backend = world.backend();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(settled(*backend));
        // A failed check at start is not an error the user must dismiss.
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QCOMPARE(backend->availableVersion(), QString());

        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->errorKind(), Backend::ErrorKind::Network, 20000);
        QCOMPARE(backend->installState(), Backend::InstallState::NotInstalled);
        QVERIFY2(backend->errorMessage().contains("versions"), qPrintable(backend->errorMessage()));
        QTRY_COMPARE(window.text("primaryButton"), QString("Try again"));
        QVERIFY(window.item("errorPanel")->isVisible());
        QVERIFY(!QFileInfo::exists(world.game()));

        serveBuild(world.server, world.first);
        window.click("primaryButton");
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
    }

    // Cancel in the middle of a download: the game directory is as before
    // (absent), no error is shown, and the next install finishes.
    void cancelMidInstall()
    {
        World world;
        for (auto it = world.first.archives.cbegin(); it != world.first.archives.cend(); ++it)
            world.server.route(it.key(), Script{.body = it.value(), .trickleIntervalMs = 10, .trickleBytes = 2048});
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_VERIFY_WITH_TIMEOUT(backend->bytesDone() > 0, 20000);
        // The window's thread is free while the engine downloads.
        QElapsedTimer responsive;
        responsive.start();
        QTest::qWait(50);
        QVERIFY(responsive.elapsed() < 1000);
        QVERIFY(backend->run(Backend::Action::Cancel));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QVERIFY(!QFileInfo::exists(world.game()));

        serveBuild(world.server, world.first);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
    }

    // Settings reach the disk atomically, come back after a restart, keep
    // keys Tavern does not know, and an unreadable file waits for the user.
    void settingsPersistAcrossARestart()
    {
        World world;
        QVERIFY(writeFile(world.settingsPath(), R"({"format": 1, "illustration": "table", "fromTheFuture": {"x": 7}})"));
        {
            auto backend = world.backend();
            QTRY_COMPARE(backend->settings()->illustration(), QString("table"));
            Settings &settings = *backend->settings();
            QVERIFY(settings.change(Settings::Field::CloseOnLaunch, true).ok());
            QVERIFY(settings.change(Settings::Field::Environment, "DXVK_HUD=fps").ok());
            QVERIFY(settings.change(Settings::Field::UpdateBeforePlaying, false).ok());
            QTRY_COMPARE(settings.saveCount(), 3);
            QCOMPARE(settings.saveState(), Settings::SaveState::Saved);
            QTRY_VERIFY(backend->idle() || backend->installState() != Backend::InstallState::Unknown);
        }
        const QJsonObject saved = QJsonDocument::fromJson(readFile(world.settingsPath())).object();
        QCOMPARE(saved.value("closeOnLaunch").toBool(), true);
        QCOMPARE(saved.value("fromTheFuture").toObject().value("x").toInt(), 7);
        QCOMPARE(QFileInfo(world.settingsPath()).permissions() & (QFile::ReadOther | QFile::ReadGroup), QFileDevice::Permissions{});
        {
            auto backend = world.backend();
            QTRY_COMPARE(backend->settings()->closeOnLaunch(), true);
            QCOMPARE(backend->settings()->environment(), QString("DXVK_HUD=fps"));
            QCOMPARE(backend->settings()->updateBeforePlaying(), false);
            QCOMPARE(backend->settings()->illustration(), QString("table"));
        }
        // A broken file: defaults, and nothing written until the user says.
        const QByteArray broken = R"({"format": 1, "region": "mars"})";
        QVERIFY(writeFile(world.settingsPath(), broken));
        auto backend = world.backend();
        QTRY_COMPARE(backend->settings()->saveState(), Settings::SaveState::Unreadable);
        QVERIFY2(backend->settings()->saveError().contains("region"), qPrintable(backend->settings()->saveError()));
        QVERIFY(backend->settings()->change(Settings::Field::Firelight, false).ok());
        QTest::qWait(200);
        QCOMPARE(readFile(world.settingsPath()), broken);
        // The real write ends later, on the file thread.
        QVERIFY(!backend->settings()->replaceUnreadable());
        QTRY_COMPARE(backend->settings()->saveState(), Settings::SaveState::Saved);
        QCOMPARE(QJsonDocument::fromJson(readFile(world.settingsPath())).object().value("firelight").toBool(true), false);
    }

    // With the patch service gone, Play starts the
    // installed game; with "update before playing" off nothing is asked.
    void noNetworkDoesNotKeepTheGameFromStarting()
    {
        World world;
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(world.logIn());
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);

        world.failPatchService();
        const int asked = world.server.hitCount("/hsb/versions");
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QVERIFY(world.server.hitCount("/hsb/versions") > asked);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        stopGame(*backend);

        // Off: a newer build is served, but Play does not look for it.
        serveBuild(world.server, world.second);
        QVERIFY(backend->settings()->change(Settings::Field::UpdateBeforePlaying, false).ok());
        const int before = world.server.hitCount("/hsb/versions");
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QCOMPARE(world.server.hitCount("/hsb/versions"), before);
        QCOMPARE(backend->installedVersion(), QString("1.0.0.100"));
        stopGame(*backend);
    }

    // The game's own settings from the settings
    // page reach the game's options file with the game's exact spelling, the
    // screen mode and size as Unity's start arguments; nothing is written
    // while the game runs; unknown lines and their order stay.
    void gameSettingsReachTheGame()
    {
        World world;
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(world.logIn());
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
        QVERIFY(backend->settings()->change(Settings::Field::UpdateBeforePlaying, false).ok());

        Settings &settings = *backend->settings();
        const auto game = [&settings](const char *name, const QVariant &value) {
            return settings.change(Settings::Field::GameOption, QVariantMap{{"name", name}, {"value", value}}).ok();
        };
        QVERIFY(settings.change(Settings::Field::ScreenMode, int(SettingsValues::ScreenMode::Window)).ok());
        QVERIFY(settings.change(Settings::Field::WindowSize, "1920x1080").ok());
        QVERIFY(game("soundVolume", 40));
        QVERIFY(game("musicVolume", 0));
        QVERIFY(game("dialogueVolume", 55));
        QVERIFY(game("monoSound", 1));
        QVERIFY(game("screenShake", 0));
        QVERIFY(game("streamerMode", 1));
        QVERIFY(game("signatureText", 3));
        // Refused: out of range, unknown name.
        QVERIFY(!game("soundVolume", 101));
        QVERIFY(!game("sound", 0));
        QTRY_COMPARE(settings.saveCount(), 10);
        // Kept in Tavern's settings file under "game".
        const QJsonObject saved = QJsonDocument::fromJson(readFile(world.settingsPath())).object();
        QCOMPARE(saved.value("screenMode").toString(), QString("window"));
        QCOMPARE(saved.value("game").toObject().value("signatureText").toInt(), 3);

        // A profile the game has never started with (no clientOptionsVersion):
        // the master and music volumes are written as the game's migration
        // will turn them into the chosen ones (src/game/gameoptions.h).
        world.forgetRecord();
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QVERIFY(world.recordReady());
        QByteArray options = readFile(world.record() + "/options");
        for (const char *line : {"soundvolume=0.2012\n", "musicvolume=0.0\n", "dialogvolume=0.55\n", "soundmonoenabled=True\n",
                                 "ScreenshakeEnabled=False\n", "streamerMode=True\n", "SignatureDisplayPreference=3\n"})
            QVERIFY2(options.contains(line), qPrintable(QString::fromLatin1(line) + " not in:\n" + options));
        // What the game decides stays out of the file.
        for (const char *key : {"soundeffectvolume=", "ambiencevolume=", "backgroundsound=", "spjNarrativeAutoplay="})
            QVERIFY2(!options.contains(key), key);
        const QStringList arguments = QString::fromUtf8(readFile(world.record() + "/args")).split('\n');
        const qsizetype mode = arguments.indexOf("-screen-fullscreen");
        QVERIFY2(mode > 0, qPrintable(arguments.join(' ')));
        QCOMPARE(arguments.mid(mode, 6), QStringList({"-screen-fullscreen", "0", "-screen-width", "1920", "-screen-height", "1080"}));

        // While the game runs a change is saved for Tavern but the game's
        // file is left alone.
        const QString path = game::optionsFilePath(game::gameDirectoriesUnder(world.home()));
        const QByteArray running = readFile(path);
        QVERIFY(game("ambienceVolume", 20));
        QTRY_COMPARE(settings.saveCount(), 11);
        QTest::qWait(300);
        QCOMPARE(readFile(path), running);
        stopGame(*backend);

        // The game rewrote its file meanwhile (here: by hand, as it does on
        // exit, at format 4, with lines Tavern does not know): the next start
        // changes only the setting changed in Tavern, in place, and keeps
        // the rest and its order.
        const QByteArray played = "# kept\nclientOptionsVersion=4\nSignatureDisplayPreference=3\nzzUnknown=keep=this\n"
                                  "ambiencevolume=1\nsoundvolume=0.4\nstreamerMode=True\nmusicvolume=0\nTargetFrameRate=11\n"
                                  "dialogvolume=0.55\ngraphicsquality=0\nScreenshakeEnabled=False\nsoundmonoenabled=True\n";
        QVERIFY(writeFile(path, played));
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QTest::qWait(300);
        options = readFile(path);
        QCOMPARE(options, QByteArray(played).replace("ambiencevolume=1\n", "ambiencevolume=0.2\n"));
        stopGame(*backend);

        // "Game decides" again: the key goes, nothing else.
        QVERIFY(game("ambienceVolume", QVariant()));
        QVERIFY(settings.change(Settings::Field::ScreenMode, int(SettingsValues::ScreenMode::Game)).ok());
        QVERIFY(settings.change(Settings::Field::WindowSize, "").ok());
        world.forgetRecord();
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QVERIFY(world.recordReady());
        QCOMPARE(readFile(path), QByteArray(played).replace("ambiencevolume=1\n", ""));
        QVERIFY(!readFile(world.record() + "/args").contains("-screen-"));
        stopGame(*backend);
    }

    // The spelling of each option (as the game's LocalOptions reads it): fractions with a dot, the
    // game's True/False, the volume migration by file format.
    void gameOptionsAreSpelledAsTheGameReadsThem()
    {
        using O = game::GameOption;
        QCOMPARE(game::encodeOption(O::SoundVolume, 40, 4), QByteArray("0.4"));
        QCOMPARE(game::encodeOption(O::SoundVolume, 40, 0), QByteArray("0.2012"));
        QCOMPARE(game::encodeOption(O::SoundVolume, 100, 0), QByteArray("1.0"));
        QCOMPARE(game::encodeOption(O::MusicVolume, 60, 0), QByteArray("0.3"));
        QCOMPARE(game::encodeOption(O::MusicVolume, 60, 3), QByteArray("0.6"));
        QCOMPARE(game::encodeOption(O::SoundVolume, 60, 3), QByteArray("0.409"));
        QCOMPARE(game::encodeOption(O::EffectsVolume, 5, 0), QByteArray("0.05"));
        QCOMPARE(game::encodeOption(O::BackgroundSound, 0, 4), QByteArray("False"));
        QCOMPARE(game::encodeOption(O::NarrativeAutoplay, 1, 4), QByteArray("True"));
        QCOMPARE(game::encodeOption(O::SignatureText, 0, 4), QByteArray("0"));
        // The keys, exactly as tools/game_options_keys.json names them.
        QFile table(QStringLiteral(TAVERN_SOURCE_ROOT "/tools/game_options_keys.json"));
        QVERIFY(table.open(QIODevice::ReadOnly));
        QStringList known;
        for (const QJsonValue key : QJsonDocument::fromJson(table.readAll()).object().value("keys").toArray())
            known.append(key.toObject().value("name").toString());
        for (const game::GameOptionKey &row : game::gameOptionKeys())
            QVERIFY2(known.contains(QString::fromLatin1(row.key)), row.key.data());
        // The migration's arithmetic, against a trial with the game: it
        // turned 0.375 into 0.5709385, so writing 0.5709^1.75 gives
        // back 0.5709 after the game's x^0.5714286.
        QVERIFY(std::abs(std::pow(game::encodeOption(O::SoundVolume, 57, 0).toDouble(), 0.5714286) - 0.57) < 0.001);
    }

    // A start that fails at once is a Launch error with the end of the
    // game's output; the lock is let go.
    void aFailedStartShowsTheLogTail()
    {
        World world;
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(world.logIn());
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
        QVERIFY(backend->settings()->change(Settings::Field::Environment, "FAKE_GAME=fail").ok());
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->errorKind(), Backend::ErrorKind::Launch, 20000);
        QCOMPARE(backend->gameState(), Backend::GameState::Stopped);
        QVERIFY2(backend->errorMessage().contains("fake game: failing at once"), qPrintable(backend->errorMessage()));
        QVERIFY(backend->errorMessage().contains("status 3"));
        QTRY_VERIFY(!launch::currentLockHolder(world.game()));
        // Without a token the start is refused before anything runs.
        backend->dismissError();
        QVERIFY(backend->run(Backend::Action::LogOut));
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedOut);
        QVERIFY(!QFileInfo::exists(world.game() + "/token"));
    }

    // Another Tavern installing the folder: Busy, with "Try again".
    void aHeldLockIsBusy()
    {
        World world;
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        // Another install holds the lock; it made the folder first (the lock
        // makes nothing above its side directory).
        QVERIFY(QDir().mkpath(QFileInfo(world.game()).absolutePath()));
        auto held = launch::InstallLock::acquire(world.game(), launch::LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY(held);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->errorKind(), Backend::ErrorKind::Busy, 10000);
        QVERIFY2(backend->errorMessage().contains("tavern install"), qPrintable(backend->errorMessage()));
        held.value().release();
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
    }

    // Quitting Tavern leaves the game running and the folder locked; the
    // next Tavern shows it as running and can stop it.
    void theGameOutlivesTavern()
    {
        World world;
        qint64 pid = 0;
        {
            auto backend = world.backend();
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
            QVERIFY(backend->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
            QVERIFY(world.logIn());
            QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
            QVERIFY(backend->run(Backend::Action::Play));
            QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
            pid = backend->gameProcessId();
            QVERIFY(processAlive(pid));
        }
        QVERIFY2(processAlive(pid), "quitting Tavern stopped the game");
        const auto holder = launch::currentLockHolder(world.game());
        QVERIFY(holder);
        QCOMPARE(holder->gamePid, pid);

        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 10000);
        QCOMPARE(backend->gameProcessId(), pid);
        QVERIFY(!backend->allows(Backend::Action::Verify));
        stopGame(*backend);
        QTRY_VERIFY(!processAlive(pid));
    }

    // The start-up check shows the disk at once and then waits for
    // the patch service; an install started meanwhile ends well, and the
    // check's late answer (read from the disk before the install) must not
    // put "not installed" back.
    void aLateStartUpCheckDoesNotUndoAnInstall()
    {
        World world;
        const QByteArray versions = world.first.whole.value("/hsb/versions");
        QVERIFY(!versions.isEmpty());
        world.server.route("/hsb/versions", QList<Script>{Script{.body = versions, .headerDelayMs = 1200}, Script{.body = versions}});
        auto backend = world.backend();
        QList<Backend::InstallState> seen;
        connect(backend.get(), &Backend::stateChanged, this, [&] { seen.append(backend->installState()); });
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QTRY_COMPARE(world.server.hitCount("/hsb/versions"), 1);
        QVERIFY(backend->availableVersion().isEmpty());
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        seen.clear();
        // Past the late answer, and every job done.
        QTest::qWait(1500);
        QTRY_VERIFY_WITH_TIMEOUT(settled(*backend), 20000);
        QCOMPARE(backend->installState(), Backend::InstallState::Installed);
        QVERIFY2(!seen.contains(Backend::InstallState::NotInstalled), "a late answer showed the game as not installed");
        QCOMPARE(backend->installedVersion(), QString("1.0.0.100"));
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
    }

    // Closing the window while the patch service has taken the
    // version check's connection and never answers: the backend goes at
    // once instead of waiting out the timeouts and the retry.
    void closingDoesNotWaitForTheVersionCheck()
    {
        World world;
        world.server.route("/hsb/versions", Script{.headerDelayMs = 600000});
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QTRY_COMPARE(world.server.hitCount("/hsb/versions"), 1);
        QElapsedTimer clock;
        clock.start();
        backend.reset();
        const qint64 took = clock.elapsed();
        qInfo().noquote() << "closing with a version check that never ends took" << took << "ms";
        QVERIFY2(took < 500, qPrintable(QString::number(took)));
        // The same while Play's check waits.
        World second;
        auto playing = second.backend();
        QTRY_COMPARE_WITH_TIMEOUT(playing->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(playing->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(playing->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(second.logIn());
        QTRY_COMPARE(playing->loginState(), Backend::LoginState::LoggedIn);
        QVERIFY(settled(*playing));
        second.server.route("/hsb/versions", Script{.headerDelayMs = 600000});
        const int asked = second.server.hitCount("/hsb/versions");
        QVERIFY(playing->run(Backend::Action::Play));
        QTRY_COMPARE(second.server.hitCount("/hsb/versions"), asked + 1);
        clock.restart();
        playing.reset();
        QVERIFY2(clock.elapsed() < 500, qPrintable(QString::number(clock.elapsed())));
    }

    // Closing the window while the install waits for a
    // metadata request a server never answers (its own versions table, the
    // build config, an archive index): the backend goes at once, without
    // waiting out the timeouts and the retry.
    void closingDoesNotWaitForTheInstallsRequests()
    {
        for (const char *what : {"versions", "build config", "archive index"}) {
            World world;
            QByteArray path = "/hsb/versions";
            for (auto it = world.first.whole.cbegin(); it != world.first.whole.cend(); ++it) {
                if (qstrcmp(what, "build config") == 0 && it.key().contains("/config/") && it.value().startsWith("# Build"))
                    path = it.key();
                if (qstrcmp(what, "archive index") == 0 && it.key().endsWith(".index"))
                    path = it.key();
            }
            auto backend = world.backend();
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
            const int asked = world.server.hitCount(path);
            world.server.route(path, Script{.headerDelayMs = 600000});
            QVERIFY(backend->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(world.server.hitCount(path), asked + 1, 10000);
            QElapsedTimer clock;
            clock.start();
            backend.reset();
            const qint64 took = clock.elapsed();
            qInfo().noquote() << "closing while the install waits for its" << what << "took" << took << "ms";
            QVERIFY2(took < 500, qPrintable(QStringLiteral("%1: %2 ms").arg(QLatin1String(what)).arg(took)));
        }
    }

    // A stop is bound to the game it was asked for. A game left
    // by a Tavern that quit ignores SIGTERM; before the grace period ends
    // the lock names another game (recorded first, then the old one ends,
    // so no look at the lock sees a gap): the late kill must not reach it.
    void aLateKillDoesNotReachTheNextGame()
    {
        World world;
        qint64 first = 0;
        {
            auto backend = world.backend();
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
            QVERIFY(backend->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
            QVERIFY(world.logIn());
            QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
            QVERIFY(backend->settings()->change(Settings::Field::Environment, "FAKE_GAME=stubborn").ok());
            QVERIFY(backend->settings()->change(Settings::Field::UpdateBeforePlaying, false).ok());
            QTRY_COMPARE(backend->settings()->saveCount(), 2);
            world.forgetRecord();
            QVERIFY(backend->run(Backend::Action::Play));
            QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
            QVERIFY(world.recordReady());
            first = backend->gameProcessId();
        }
        QVERIFY(processAlive(first));
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 10000);
        QCOMPARE(backend->gameProcessId(), first);
        QVERIFY(backend->run(Backend::Action::Stop));
        QTest::qWait(300);
        QVERIFY2(processAlive(first), "the stubborn game ended on SIGTERM");

        QProcess next;
        next.setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession);
        next.start(QStringLiteral("sleep"), {QStringLiteral("60")});
        QVERIFY(next.waitForStarted());
        const qint64 nextPid = next.processId();
        QVERIFY(writeLockRecord(world.game(), nextPid));
        ::kill(-pid_t(first), SIGKILL);
        QTRY_VERIFY(!processAlive(first) || processState(first) == 'Z');
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameProcessId(), nextPid, 5000);
        // Past the grace period (2 s) of the stop asked for the first game.
        QTest::qWait(2500);
        const bool survived = processAlive(nextPid) && processState(nextPid) != 'Z';
        ::kill(-pid_t(nextPid), SIGKILL);
        next.waitForFinished(5000);
        QVERIFY2(survived, "the kill meant for the first game reached the next one");
    }

    // Review N6: the check before a start wants each of the six player
    // files in the marker exactly once; a marker that names one twice at the
    // cost of another is a changed player, even when the twice-named one is
    // fine and the missing one is gone from the disk.
    void aPlayerMarkerNamingAFileTwiceIsRefused()
    {
        World world;
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(world.logIn());
        QVERIFY(settled(*backend));
        const launch::PreflightReport before = launch::checkLaunchable(world.game(), launch::LaunchPurpose::Play);
        QVERIFY2(before.launchable(), before.problems.empty() ? "" : qPrintable(before.problems.front().message));
        const QString markerPath = world.game() + "/.tavern-unity-player.json";
        QJsonObject marker = QJsonDocument::fromJson(readFile(markerPath)).object();
        QJsonArray files = marker.value("files").toArray();
        QCOMPARE(files.size(), 6);
        const QString dropped = files.at(1).toObject().value("path").toString();
        files[1] = files.at(0);
        marker.insert("files", files);
        QVERIFY(writeFile(markerPath, QJsonDocument(marker).toJson()));
        QVERIFY(QFile::remove(world.game() + "/" + dropped));
        const launch::PreflightReport report = launch::checkLaunchable(world.game(), launch::LaunchPurpose::Play);
        QVERIFY2(!report.launchable(), qPrintable(dropped + " is gone, yet the game counts as launchable"));
        QCOMPARE(report.problems.front().kind, launch::LaunchError::PlayerChanged);
    }

    // The options file rules of src/game/gameoptions.h: only changed
    // settings are written, the player's own change in the game stays,
    // unknown lines and their order stay, "game decides" removes the key.
    void gameOptionsRespectThePlayersChoice()
    {
        QTemporaryDir root;
        const game::GameDirectories dirs = game::gameDirectoriesUnder(root.path());
        const QString path = game::optionsFilePath(dirs);
        QVERIFY(writeFile(path, "# mine\nTargetFrameRate=11\nsoundvolume=0.5\ngraphicsquality=2\n"));
        using O = game::GameOption;
        // First start, everything at Tavern's defaults: the quality the file
        // names stays, nothing else is written.
        QList<game::WantedOption> wanted{{O::GraphicsQuality, 0, true}, {O::FrameRateLimit, std::nullopt, true}, {O::VSync, 1, true}};
        auto applied = game::applyGameOptions(dirs, wanted);
        QVERIFY(applied);
        QCOMPARE(readFile(path), QByteArray("# mine\nTargetFrameRate=11\nsoundvolume=0.5\ngraphicsquality=2\n"));
        // Chosen in Tavern: written in place and at the end.
        wanted = {{O::GraphicsQuality, 1, false}, {O::FrameRateLimit, 144, false}, {O::VSync, 0, false}};
        QVERIFY(game::applyGameOptions(dirs, wanted));
        QCOMPARE(readFile(path),
                 QByteArray("# mine\nTargetFrameRate=11\nsoundvolume=0.5\ngraphicsquality=1\ntargetframerate=144\nvsync=0\n"));
        // The player changes the quality in the game; Tavern's unchanged
        // setting leaves it alone.
        QVERIFY(writeFile(path, "# mine\nTargetFrameRate=11\nsoundvolume=0.5\ngraphicsquality=2\ntargetframerate=144\nvsync=0\n"));
        QVERIFY(game::applyGameOptions(dirs, wanted));
        QVERIFY(readFile(path).contains("graphicsquality=2\n"));
        // "Game decides" removes the key and nothing else.
        wanted[1] = {O::FrameRateLimit, std::nullopt, true};
        QVERIFY(game::applyGameOptions(dirs, wanted));
        QCOMPARE(readFile(path), QByteArray("# mine\nTargetFrameRate=11\nsoundvolume=0.5\ngraphicsquality=2\nvsync=0\n"));
        // A quality removed from the file comes back (a game without one
        // draws Medium).
        QVERIFY(writeFile(path, "soundvolume=0.5\n"));
        QVERIFY(game::applyGameOptions(dirs, wanted));
        QVERIFY(readFile(path).contains("graphicsquality=1\n"));
        QVERIFY(readFile(path).contains("vsync=0\n"));
    }

    // The login through the window: "Log in" shows Battle.net's page (the fake
    // site of tests/login) in the window's login page, the page's callback
    // saves the token and the window moves on by itself; "Log out" removes
    // it. Then the system browser's way: the window waits, the real
    // `tavern login --callback URI` (no display, no web engine) hands the
    // address over, and `tavern logout` removes the token again.
    void logInAndOutThroughTheWindow()
    {
        World world;
        test::FakeSite site;
        QVERIFY(site.start());
        BrowserRecorder browser;
        for (const char *scheme : {"http", "https", "blizzard-hearthstone", "wtcg"})
            QDesktopServices::setUrlHandler(QString::fromLatin1(scheme), &browser, "open");
        const QString runtime = world.root.filePath(QStringLiteral("run"));
        QDir().mkpath(runtime);
        QFile::setPermissions(runtime, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString mime = world.root.filePath(QStringLiteral("xdg-mime"));
        QVERIFY(writeFile(mime, "#!/bin/sh\n[ \"$1\" = query ] && echo local.tavern.Login.desktop\nexit 0\n"));
        QFile::setPermissions(mime, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        login::BridgeOptions bridge;
        bridge.loginUrl = QUrl(site.url(QStringLiteral("battle"), QStringLiteral("/next")));
        bridge.siteDomains = {QStringLiteral("battle.localhost")};
        bridge.identityProviderDomains = {QStringLiteral("idp.localhost")};
        bridge.accountHost = QStringLiteral("account.battle.localhost");
        bridge.allowPlainHttp = true;
        bridge.callbackSocketPath = runtime + QStringLiteral("/tavern-login-callback");
        bridge.xdgMime = mime;
        RealBackend::Options options = world.options();
        options.login = std::make_unique<app::WebLogin>(loginLibrary->bridge(), bridge);
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->loginAvailable());
        QCOMPARE(backend->loginState(), Backend::LoginState::LoggedOut);

        // The page shows the form, then (as a finished login does) sends
        // the browser to the callback.
        site.setNext("redirectjs");
        window.click("logInButton");
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggingIn);
        QTRY_VERIFY(window.item("loginView") && window.item("loginView")->isVisible());
        QVERIFY(!window.item("mainPage")->isEnabled());
        // Kept beside the game directory, which is not made for it
        // (src/game/tokenplace.h): the installer makes it.
        QTRY_VERIFY_WITH_TIMEOUT(game::tokenFilePresent(world.game()), 30000);
        QVERIFY(!QFileInfo::exists(world.game()));
        // "Logged in" stays a moment, then the window moves on by itself.
        QTRY_COMPARE(window.text("panelTitle"), QString("Logged in"));
        QTRY_COMPARE_WITH_TIMEOUT(backend->loginState(), Backend::LoginState::LoggedIn, 5000);
        QTRY_VERIFY(!window.item("loginPage")->isVisible());
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        // The token is saved encrypted for this user, never as sent.
        const QByteArray saved = readFile(game::tokenStorePath(world.game()));
        QVERIFY(!saved.isEmpty());
        QVERIFY(!saved.contains(site.tokenFor("redirectjs")));
        QVERIFY(browser.urls.isEmpty());

        // Logged in before the first install: the install keeps the login.
        window.click("primaryButton");
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 30000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QCOMPARE(readFile(game::tokenFilePath(world.game())), saved);
        QCOMPARE(backend->loginState(), Backend::LoginState::LoggedIn);

        // Log out with the window's button.
        window.click("logOutButton");
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedOut);
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(world.game())));
        // Installed and logged out: logging in is the main action now.
        QTRY_COMPARE(window.text("primaryButton"), QString("Log in"));

        // A failed login says why in the login page and leaves no error on
        // the main page after Back.
        site.setNext("linking");
        window.click("primaryButton");
        QTRY_COMPARE_WITH_TIMEOUT(window.text("panelTitle"), QString("The login did not finish"), 30000);
        QTRY_VERIFY(window.item("accountSiteButton")->isVisible());
        window.click("loginBackButton");
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedOut);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QTRY_VERIFY(!window.item("loginPage")->isVisible());
        QTRY_COMPARE(window.text("primaryButton"), QString("Log in"));

        // The system browser: the window waits for the callback, which
        // comes from the real command, as local.tavern.Login.desktop runs it.
        site.setNext("styled");
        window.click("primaryButton");
        QTRY_VERIFY_WITH_TIMEOUT(window.item("systemBrowserButton") && window.item("systemBrowserButton")->isVisible(), 30000);
        window.click("systemBrowserButton");
        QTRY_COMPARE(browser.urls.size(), 1);
        QCOMPARE(browser.urls.first().path(), QString("/next"));
        QTRY_COMPARE(window.text("panelTitle"), QString("Waiting for the browser"));
        QCOMPARE(backend->loginState(), Backend::LoginState::LoggingIn);
        const QByteArray callback = site.callbackFor("browser");
        QProcess command;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"DISPLAY", "WAYLAND_DISPLAY", "QT_QPA_PLATFORM"})
            environment.remove(QString::fromLatin1(name));
        environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), runtime);
        command.setProcessEnvironment(environment);
        command.start(QStringLiteral(TAVERN_BINARY), {QStringLiteral("login"), QStringLiteral("--callback"),
                                                      QString::fromLatin1(callback), QStringLiteral("--json")});
        QElapsedTimer clock;
        clock.start();
        while (command.state() != QProcess::NotRunning && clock.elapsed() < 20000)
            QTest::qWait(20);
        const QByteArray answer = command.readAllStandardOutput();
        const QByteArray complaints = command.readAllStandardError();
        QVERIFY2(command.exitCode() == 0, complaints.constData());
        QCOMPARE(QJsonDocument::fromJson(answer).object().value("state").toString(), QString("logged-in"));
        QVERIFY(!(answer + complaints).contains(site.tokenFor("browser")));
        QTRY_COMPARE_WITH_TIMEOUT(backend->loginState(), Backend::LoginState::LoggedIn, 5000);
        QVERIFY(QFileInfo::exists(game::tokenFilePath(world.game())));

        // Logout recognises a game directory by the installer's
        // state file; the name src/game looks for is the installer's.
        QCOMPARE(install::statePath(world.game()), world.game() + "/.tavern/install.json");
        QCOMPARE(game::gameDirectoryKind(world.game()), game::GameDirectoryKind::Installed);
        // `tavern logout`, without a display.
        command.start(QStringLiteral(TAVERN_BINARY), {QStringLiteral("logout"), QStringLiteral("--game-dir"), world.game(),
                                                      QStringLiteral("--json")});
        QVERIFY(command.waitForFinished(10000));
        QCOMPARE(command.exitCode(), 0);
        QCOMPARE(QJsonDocument::fromJson(command.readAllStandardOutput()).object().value("removed").toBool(), true);
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(world.game())));
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedOut);
        for (const char *scheme : {"http", "https", "blizzard-hearthstone", "wtcg"})
            QDesktopServices::unsetUrlHandler(QString::fromLatin1(scheme));
    }

    // The login seam without the login library (a program that could not
    // load libtavern-login.so): "Log in" says that logging in is not
    // available, and a token saved elsewhere counts.
    // The game refused the saved login: after the game the window says so
    // and offers to log in again, with Play still beside it; the fact
    // survives a restart, a later game that logs in undoes it, and so does
    // a new login. The run's Player.log is kept.
    void aRefusedLoginIsSaidAfterTheGame()
    {
        World world;
        auto backend = world.backend();
        std::optional<Window> window;
        window.emplace();
        QVERIFY(window->load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(world.logIn());
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
        QTRY_COMPARE(window->text("primaryButton"), QString("Play"));
        QVERIFY(!backend->loginRefused());

        QVERIFY(backend->settings()->change(Settings::Field::Environment, "FAKE_GAME=refused").ok());
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Stopped, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(backend->loginRefused(), 10000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QCOMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
        QCOMPARE(backend->primaryAction(), Backend::Action::LogIn);
        QVERIFY(backend->allows(Backend::Action::Play));
        QTRY_COMPARE(window->text("headline"), QString("Log in again to play"));
        QCOMPARE(window->text("detail"), QString("Battle.net did not accept your saved login the last time the game started."));
        QCOMPARE(window->text("primaryButton"), QString("Log in again"));
        QVERIFY(window->item("playButton") && window->item("playButton")->isVisible());
        QCOMPARE(window->text("playButton"), QString("Play anyway"));
        // The saved login was left as it was.
        QVERIFY(game::tokenFilePresent(world.game()));
        // The run's Player.log, kept beside the game's output.
        const QStringList copies = QDir(world.home() + "/.local/state/tavern").entryList({QStringLiteral("player-*.log")}, QDir::Files);
        QCOMPARE(copies.size(), 1);
        QCOMPARE(readFile(world.home() + "/.local/state/tavern/" + copies.first()), QByteArray("fake game: its player log\n"));
        // Nothing of the login log in Tavern's record.
        QVERIFY(!readFile(world.root.filePath(QStringLiteral("state/tavern/game-login.json"))).contains("challenge"));

        // A Tavern started afterwards still says it, from Tavern's own
        // record (no game runs meanwhile).
        {
            auto restarted = world.backend();
            QTRY_VERIFY_WITH_TIMEOUT(restarted->loginRefused(), 10000);
            QTRY_COMPARE(restarted->primaryAction(), Backend::Action::LogIn);
        }

        // "Play anyway" starts the game with the saved login; this time the
        // game takes it, and the notice goes.
        QVERIFY(backend->settings()->change(Settings::Field::Environment, "FAKE_GAME=accepted").ok());
        window->click("playButton");
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Stopped, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!backend->loginRefused(), 10000);
        QTRY_COMPARE(window->text("primaryButton"), QString("Play"));

        // Refused again, then a new login: the notice goes without the game.
        QVERIFY(backend->settings()->change(Settings::Field::Environment, "FAKE_GAME=refused").ok());
        QTest::qWait(1100); // a new second: another run directory
        QVERIFY(backend->run(Backend::Action::Play));
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Running, 20000);
        QTRY_COMPARE_WITH_TIMEOUT(backend->gameState(), Backend::GameState::Stopped, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(backend->loginRefused(), 10000);
        QTest::qWait(20);
        QVERIFY(world.logIn());
        QTRY_VERIFY_WITH_TIMEOUT(!backend->loginRefused(), 10000);
        QTRY_COMPARE(window->text("primaryButton"), QString("Play"));
        // At most five copies of Player.log stay; three games so far.
        QCOMPARE(QDir(world.home() + "/.local/state/tavern").entryList({QStringLiteral("player-*.log")}, QDir::Files).size(), 3);

        // "Check files" with the logs and the switch's file there: nothing
        // to repair, and Tavern's files stay as they are.
        backend->setNetLog(true);
        QTRY_COMPARE(backend->netLog(), Backend::NetLog::On);
        QVERIFY(backend->run(Backend::Action::Verify));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QCOMPARE(backend->errorKind(), Backend::ErrorKind::NoError);
        QCOMPARE(backend->netLog(), Backend::NetLog::On);
        QCOMPARE(QDir(world.home() + "/.local/state/tavern").entryList({QStringLiteral("player-*.log")}, QDir::Files).size(), 3);
    }

    // The detailed network log switch: the game's log.config written and
    // removed through the engine, the game's own setup left alone, and
    // the folder of the logs opened.
    void theNetworkLogSwitchThroughTheWindow()
    {
        World world;
        BrowserRecorder files;
        QDesktopServices::setUrlHandler(QStringLiteral("file"), &files, "open");
        const auto unset = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("file")); });
        auto backend = world.backend();
        QTRY_COMPARE_WITH_TIMEOUT(backend->netLog(), Backend::NetLog::Off, 10000);
        QCOMPARE(backend->logsFolder(), world.home() + QStringLiteral("/.local/state/tavern"));
        const QString config = world.home() + QStringLiteral("/Library/Preferences/Blizzard/Hearthstone/log.config");
        backend->setNetLog(true);
        QTRY_COMPARE(backend->netLog(), Backend::NetLog::On);
        QCOMPARE(readFile(config), game::netLogConfig());
        backend->setNetLog(false);
        QTRY_COMPARE(backend->netLog(), Backend::NetLog::Off);
        QVERIFY(!QFileInfo::exists(config));
        // The game's own setup: seen by the next look, never changed.
        QVERIFY(writeFile(config, "[GameNetLogger]\nLogLevel=3\n"));
        QTRY_COMPARE(backend->netLog(), Backend::NetLog::Foreign);
        QVERIFY(!backend->netLogChangeable());
        backend->setNetLog(true);
        backend->setNetLog(false);
        QTest::qWait(300);
        QCOMPARE(readFile(config), QByteArray("[GameNetLogger]\nLogLevel=3\n"));
        QVERIFY(QFile::remove(config));
        QTRY_COMPARE(backend->netLog(), Backend::NetLog::Off);
        // The folder, made when no game has run yet, in the file manager.
        backend->openLogsFolder();
        QTRY_COMPARE(files.urls.size(), 1);
        QCOMPARE(files.urls.first(), QUrl::fromLocalFile(world.home() + QStringLiteral("/.local/state/tavern")));
        QVERIFY(QFileInfo(world.home() + QStringLiteral("/.local/state/tavern")).isDir());
    }

    void theLoginPlaceholderSaysSo()
    {
        World world;
        auto backend = world.backend();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(!backend->loginAvailable());
        QVERIFY(backend->run(Backend::Action::LogIn));
        QTRY_COMPARE(backend->errorKind(), Backend::ErrorKind::Login);
        QCOMPARE(backend->loginState(), Backend::LoginState::LoggedOut);
        QTRY_COMPARE(window.text("errorTitle"), QString("Logging in from Tavern is not available."));
        QVERIFY(window.item("loginSlot"));
        QVERIFY(!window.item("loginSlot")->isVisible());
        QVERIFY(world.logIn());
        QTRY_COMPARE(backend->loginState(), Backend::LoginState::LoggedIn);
    }

    // `tavern status`, the command behind the window's version check.
    void theStatusCommandSaysWhatTheWindowShows()
    {
        World world;
        const auto status = [&world](const QStringList &extra) {
            QProcess tavern;
            tavern.start(QStringLiteral(TAVERN_BINARY), QStringList{"status", "--game-dir", world.game(), "--patch-url",
                                                                     world.server.base().toString(), "--json"} + extra);
            // The server answers from this thread's event loop.
            QElapsedTimer clock;
            clock.start();
            while (tavern.state() != QProcess::NotRunning && clock.elapsed() < 20000)
                QTest::qWait(20);
            return QJsonDocument::fromJson(tavern.readAllStandardOutput()).object();
        };
        QJsonObject report = status({});
        QCOMPARE(report.value("installed").toBool(true), false);
        QCOMPARE(report.value("available").toObject().value("version").toString(), QString("1.0.0.100"));
        {
            auto backend = world.backend();
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
            QVERIFY(backend->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        }
        serveBuild(world.server, world.second);
        report = status({});
        QCOMPARE(report.value("version").toString(), QString("1.0.0.100"));
        QCOMPARE(report.value("updateAvailable").toBool(), true);
        world.failPatchService();
        report = status({});
        QCOMPARE(report.value("updateAvailable").toBool(true), false);
        QCOMPARE(report.value("versionError").toObject().value("kind").toString(), QString("network"));
        report = status({"--offline"});
        QVERIFY(!report.contains("versionError"));
        QCOMPARE(report.value("installed").toBool(), true);
    }

    // ---- the Tavern folder through the real backend -------------------

    void theFirstRunComesBeforeAnythingElse()
    {
        World world;
        const FakeHome home(world.root.path());
        // A visible folder in the home directory's Games folder, which is
        // not there yet: made when the folder is chosen.
        const QString folder = world.root.filePath("home/Games/Tavern");
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_VERIFY(state.firstRun());
        // The proposal is checked at once, and nothing else starts: no
        // status check, no request to the patch service.
        QTRY_COMPARE_WITH_TIMEOUT(state.checkState(), app::FolderState::CheckState::Ready, 10000);
        QCOMPARE(state.candidatePath(), folder);
        QCOMPARE(state.candidate(), QString("~/Games/Tavern"));
        QCOMPARE(state.proposed(), QString("~/Games/Tavern"));
        QVERIFY(!QFileInfo::exists(world.root.filePath("home/Games")));
        QVERIFY(state.freeBytes() > 0);
        QCOMPARE(qint64(state.neededBytes()), locations::gameBytes);
        QTest::qWait(300);
        QCOMPARE(backend->installState(), Backend::InstallState::Unknown);
        QVERIFY(backend->allowedActions().isEmpty());
        QCOMPARE(world.server.hitCount("/hsb/versions"), 0);
        QVERIFY(!QFileInfo::exists(folder));
        // A refused folder, then the proposal again, chosen.
        QVERIFY(writeFile(world.root.filePath("home/Documents/letter.txt"), "mine"));
        state.consider(world.root.filePath("home/Documents"), app::FolderState::Purpose::Choose);
        QTRY_COMPARE(state.checkState(), app::FolderState::CheckState::Refused);
        QCOMPARE(state.finding(), app::FolderState::Finding::Foreign);
        state.choose();
        QTest::qWait(200);
        QVERIFY(state.firstRun());
        state.consider(folder, app::FolderState::Purpose::Choose);
        QTRY_COMPARE(state.checkState(), app::FolderState::CheckState::Ready);
        state.choose();
        QTRY_VERIFY_WITH_TIMEOUT(!state.firstRun(), 10000);
        QCOMPARE(backend->locations().gameDirectory, folder + "/hearthstone");
        QCOMPARE(backend->locations().store, folder + "/store");
        QCOMPARE(backend->locations().gameHome, folder + "/game-home");
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(QFileInfo(folder + "/hearthstone/.tavern/install.json").isFile());
        // A setting written later keeps the folder in the file.
        QVERIFY(backend->settings()->change(Settings::Field::VSync, false).ok());
        QTRY_COMPARE(backend->settings()->saveCount(), 1);
        const QJsonObject file = QJsonDocument::fromJson(readFile(locations::defaultSettingsPath())).object();
        QCOMPARE(file.value("tavernFolder").toString(), folder);
        QCOMPARE(file.value("vsync").toBool(true), false);
        backend.reset();
        // The next start asks nothing.
        auto again = std::make_unique<RealBackend>(folderOptions(world));
        again->begin();
        QTRY_COMPARE_WITH_TIMEOUT(again->installState(), Backend::InstallState::Installed, 10000);
        QVERIFY(!again->folder()->firstRun());
    }

    // A Games folder that already has a "Tavern" of someone else's: the
    // first page proposes the next free name instead, so it never opens
    // with a refusal of its own proposal.
    void theProposalStepsAsideFromSomeoneElsesFolder()
    {
        World world;
        const FakeHome home(world.root.path());
        QVERIFY(writeFile(world.root.filePath("home/Games/Tavern/notes.txt"), "mine"));
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_VERIFY(state.firstRun());
        QTRY_COMPARE_WITH_TIMEOUT(state.checkState(), app::FolderState::CheckState::Ready, 10000);
        QCOMPARE(state.finding(), app::FolderState::Finding::None);
        QCOMPARE(state.candidate(), QString("~/Games/Tavern-2"));
        QCOMPARE(state.proposed(), QString("~/Games/Tavern-2"));
        state.choose();
        QTRY_VERIFY_WITH_TIMEOUT(!state.firstRun(), 10000);
        QCOMPARE(backend->locations().gameDirectory, world.root.filePath("home/Games/Tavern-2/hearthstone"));
        // Their folder is as it was.
        QCOMPARE(QDir(world.root.filePath("home/Games/Tavern")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"notes.txt"});
        QTRY_VERIFY(backend->idle());
    }

    void anEarlierInstallIsKeptThroughTheWindow()
    {
        World world;
        const FakeHome home(world.root.path());
        const locations::Places legacy = locations::legacyPlaces();
        {
            // An install as Tavern made it before the folder: game and home
            // in the data directory, the store in the cache.
            RealBackend::Options options = folderOptions(world);
            options.locations = app::Locations{legacy.gameDirectory, legacy.store, legacy.gameHome, standIns()};
            options.settingsPath = world.root.filePath("before.json");
            auto before = std::make_unique<RealBackend>(std::move(options));
            before->begin();
            QTRY_COMPARE_WITH_TIMEOUT(before->installState(), Backend::InstallState::NotInstalled, 10000);
            QVERIFY(before->run(Backend::Action::Install));
            QTRY_COMPARE_WITH_TIMEOUT(before->installState(), Backend::InstallState::Installed, 20000);
            // Nothing of this window's still on its way to the server, so
            // the count below starts from all of its questions.
            QTRY_VERIFY_WITH_TIMEOUT(before->idle(), 10000);
        }
        const int fetched = world.server.hitCount("/hsb/versions");
        const QString game = md5Hex(readFile(legacy.gameDirectory + "/Data/OSX/cards0.unity3d"));
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_VERIFY(state.firstRun());
        QVERIFY(state.found());
        QCOMPARE(state.foundVersion(), QString("1.0.0.100"));
        QCOMPARE(state.foundFolder(), QString("~/.local/share/tavern"));
        QCOMPARE(state.proposed(), QString("~/Games/Tavern"));
        state.keepFound();
        QTRY_VERIFY_WITH_TIMEOUT(!state.firstRun(), 10000);
        // Kept where it is: the proposal was only looked at.
        QVERIFY(!QFileInfo::exists(world.root.filePath("home/Games")));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 10000);
        QCOMPARE(backend->installedVersion(), QString("1.0.0.100"));
        // Nothing was downloaded again: the game is the same file, and only
        // the version check asked the server.
        QCOMPARE(md5Hex(readFile(locations::legacyFolder() + "/hearthstone/Data/OSX/cards0.unity3d")), game);
        QVERIFY(QFileInfo(locations::legacyFolder() + "/store/tavern-store.json").isFile());
        QVERIFY(!QFileInfo::exists(legacy.store));
        // The window shows what is on disk first and asks the version
        // service after it (startStatus), so the question may still be on
        // its way when "Installed" shows: waited for, not counted at once.
        QTRY_VERIFY_WITH_TIMEOUT(world.server.hitCount("/hsb/versions") > fetched, 10000);
    }

    void theFolderMovesThroughTheWindow()
    {
        World world;
        const FakeHome home(world.root.path());
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-window-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString first = shm.path() + "/Tavern";
        const QString second = world.root.filePath("disk/Tavern");
        QVERIFY(locations::chooseFolder(locations::defaultSettingsPath(), first, true).ok);
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        backend->begin();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        const QString game = md5Hex(readFile(first + "/hearthstone/Data/OSX/cards0.unity3d"));
        app::FolderState &state = *backend->folder();
        QCOMPARE(state.current(), first);
        QVERIFY(state.moveAllowed());
        state.consider(second, app::FolderState::Purpose::Move);
        QTRY_COMPARE(state.checkState(), app::FolderState::CheckState::Ready);
        // Across file systems: the whole folder is copied.
        QVERIFY(state.neededBytes() > 400000);
        QList<app::FolderState::MoveStage> stages;
        connect(&state, &app::FolderState::changed, this, [&] {
            if (state.moving() && (stages.isEmpty() || stages.last() != state.moveStage()))
                stages.append(state.moveStage());
        });
        state.move();
        QVERIFY(state.moving());
        QVERIFY(backend->allowedActions().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(state.moved(), 20000);
        QVERIFY(!state.moving());
        QVERIFY2(stages.contains(app::FolderState::MoveStage::Copying), "no copying was shown");
        QCOMPARE(backend->locations().gameDirectory, second + "/hearthstone");
        QCOMPARE(md5Hex(readFile(second + "/hearthstone/Data/OSX/cards0.unity3d")), game);
        QVERIFY(!QFileInfo::exists(first));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 10000);
        QCOMPARE(state.current(), locations::shownPath(second));
    }

    // A window started with --folder shows that folder for
    // this run only; it offers no move, and nothing moves the saved one.
    void aFolderGivenForOneRunIsNotMoved()
    {
        World world;
        const FakeHome home(world.root.path());
        const QString saved = world.root.filePath("disk/Saved");
        const QString given = world.root.filePath("disk/Given");
        const QString target = world.root.filePath("disk/Target");
        QVERIFY(locations::chooseFolder(locations::defaultSettingsPath(), saved, true).ok);
        QVERIFY(QDir().mkpath(given));
        QCOMPARE(locations::writeMarker(given), QString());
        RealBackend::Options options = folderOptions(world);
        options.folder = given;
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QCOMPARE(state.current(), given);
        QTest::qWait(300);
        QVERIFY(!state.moveAllowed());
        state.consider(target, app::FolderState::Purpose::Move);
        QTRY_VERIFY(state.checkState() != app::FolderState::CheckState::Checking);
        state.move();
        QTest::qWait(1000);
        QVERIFY(QFileInfo(saved + "/.tavern-folder").isFile());
        QVERIFY(QFileInfo(given + "/.tavern-folder").isFile());
        QVERIFY(!QFileInfo::exists(target));
        QCOMPARE(QJsonDocument::fromJson(readFile(locations::defaultSettingsPath())).object().value("tavernFolder").toString(), saved);
        QCOMPARE(state.current(), given);
    }

    // Another Tavern moves the folder while this window is
    // open. The window follows it (its poll sees the settings), and an
    // install started before it noticed goes to the new place, never
    // bringing the old folder back empty.
    void aFolderMovedByAnotherTavernIsFollowed_data()
    {
        QTest::addColumn<bool>("waitForThePoll");
        QTest::newRow("seen by the poll") << true;
        QTest::newRow("found by the install") << false;
    }

    void aFolderMovedByAnotherTavernIsFollowed()
    {
        QFETCH(bool, waitForThePoll);
        World world;
        const FakeHome home(world.root.path());
        const QString first = world.root.filePath("disk/First");
        const QString second = world.root.filePath("disk/Second");
        QVERIFY(locations::chooseFolder(locations::defaultSettingsPath(), first, true).ok);
        RealBackend::Options options = folderOptions(world);
        if (!waitForThePoll)
            options.pollMs = 3600000;
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QCOMPARE(state.current(), first);
        locations::MoveRequest request;
        request.settingsPath = locations::defaultSettingsPath();
        request.to = second;
        const locations::MoveOutcome moved = locations::moveFolder(request);
        QVERIFY2(moved.ok, qPrintable(moved.error));
        QVERIFY(!QFileInfo::exists(first));
        if (waitForThePoll)
            QTRY_COMPARE_WITH_TIMEOUT(state.current(), second, 5000);
        QVERIFY(backend->run(Backend::Action::Install));
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::Installed, 20000);
        QVERIFY(QFileInfo(second + "/hearthstone/.tavern/install.json").isFile());
        QVERIFY2(!QFileInfo::exists(first), "the old folder came back");
        QCOMPARE(backend->locations().gameDirectory, second + "/hearthstone");
        QCOMPARE(state.current(), second);
    }

    // The window's Cancel reaches a copy that is running,
    // also in the middle of one large file, and so does closing the window.
    void cancellingTheWindowsMoveStopsTheCopy_data()
    {
        QTest::addColumn<bool>("close");
        QTest::newRow("the cancel button") << false;
        QTest::newRow("closing the window") << true;
    }

    void cancellingTheWindowsMoveStopsTheCopy()
    {
        QFETCH(bool, close);
        if (const QString why = noSecondFileSystem(); !why.isEmpty())
            QSKIP(qPrintable(why));
        World world;
        const FakeHome home(world.root.path());
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-window-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString first = shm.path() + "/Tavern";
        const QString second = world.root.filePath("disk/Tavern");
        QVERIFY(locations::chooseFolder(locations::defaultSettingsPath(), first, true).ok);
        // A copy that takes seconds: many empty files (each a step of the
        // copy loop) and one large file (sparse), which a cancel must also
        // stop in the middle of. Neither takes room on /dev/shm: on tmpfs a
        // file of one byte would take a page (80 000 files, 312 MB, five
        // times a container's /dev/shm).
        QVERIFY(QDir().mkpath(first + "/game-home"));
        {
            QFile big(first + "/game-home/big.bin");
            QVERIFY(big.open(QIODevice::WriteOnly));
            QVERIFY(big.resize(qint64(768) << 20));
        }
        for (int d = 0; d < 80; ++d) {
            const QByteArray directory = QFile::encodeName(first + QStringLiteral("/game-home/Cache/%1").arg(d));
            QVERIFY(QDir().mkpath(QFile::decodeName(directory)));
            for (int f = 0; f < 1000; ++f) {
                const QByteArray name = directory + "/" + QByteArray::number(f);
                const int fd = ::open(name.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
                QVERIFY2(fd >= 0, qPrintable(QStringLiteral("%1: %2").arg(QFile::decodeName(name), QString::fromLocal8Bit(std::strerror(errno)))));
                ::close(fd);
            }
        }
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        state.consider(second, app::FolderState::Purpose::Move);
        QTRY_COMPARE(state.checkState(), app::FolderState::CheckState::Ready);
        bool asked = false;
        QElapsedTimer clock;
        connect(&state, &app::FolderState::changed, this, [&] {
            if (!asked && state.moving() && state.moveStage() == app::FolderState::MoveStage::Copying) {
                asked = true;
                clock.start();
                if (!close)
                    state.cancelMove();
            }
        });
        state.move();
        QTRY_VERIFY_WITH_TIMEOUT(asked, 20000);
        if (close) {
            backend.reset();
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(!state.moving(), 20000);
            QVERIFY(!state.moved());
            QCOMPARE(state.failure(), QString());
        }
        const qint64 ended = clock.elapsed();
        qInfo() << "the move ended" << ended << "ms after the request";
        // Not the whole copy first: a step of it, then the clean-up.
        QVERIFY2(ended < 1500, qPrintable(QString::number(ended)));
        QCOMPARE(QJsonDocument::fromJson(readFile(locations::defaultSettingsPath())).object().value("tavernFolder").toString(), first);
        QCOMPARE(QFileInfo(first + "/game-home/big.bin").size(), qint64(768) << 20);
        QVERIFY(!QFileInfo::exists(second));
        QCOMPARE(QDir(world.root.filePath("disk")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList());
    }

    // Default places follow XDG (one Tavern folder, proposed in
    // $XDG_DATA_HOME/tavern), each overridable by an option.
    // A move that waits for a disk is shown in the window
    // with its place (not only logged); the game in use stays playable;
    // the disk coming back finishes the move without a restart, and
    // "Stop waiting" forgets it after the question.
    void aMoveThatWaitsForADiskIsShown_data()
    {
        QTest::addColumn<bool>("forget");
        QTest::newRow("the disk comes back") << false;
        QTest::newRow("the move is forgotten") << true;
    }

    void aMoveThatWaitsForADiskIsShown()
    {
        QFETCH(bool, forget);
        World world;
        const FakeHome home(world.root.path());
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-window-wait-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString first = shm.path() + "/Tavern";
        const QString disk = world.root.filePath("disk");
        QVERIFY(locations::chooseFolder(locations::defaultSettingsPath(), first, true).ok);
        QVERIFY(writeFile(first + "/game-home/notes.txt", "kept"));
        QVERIFY(QDir().mkpath(disk));
        // A copy stopped where it cannot clean up after itself, and then
        // its disk taken away (an empty mount point left).
        {
            CancelToken token;
            locations::MoveRequest request;
            request.settingsPath = locations::defaultSettingsPath();
            request.to = disk + "/Tavern";
            request.cancel = &token;
            request.onProgress = [&](const locations::MoveProgress &progress) {
                if (progress.stage == locations::MoveProgress::Stage::Copying && progress.filesDone >= 1) {
                    QFile::setPermissions(disk, QFile::ReadOwner | QFile::ExeOwner);
                    token.cancel();
                }
            };
            QVERIFY(!locations::moveFolder(request).ok);
            QVERIFY(QFile::setPermissions(disk, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        }
        QVERIFY(QFile::rename(disk, disk + "-away"));
        QVERIFY(QDir().mkdir(disk));
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        Window window;
        QVERIFY(window.load(*backend));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_VERIFY_WITH_TIMEOUT(state.pendingMove(), 10000);
        QCOMPARE(state.pendingWaitingFor(), disk);
        QVERIFY2(state.pendingLeftBehind().contains("saved login"), qPrintable(state.pendingLeftBehind()));
        QVERIFY(!state.moveAllowed());
        QTRY_VERIFY(window.item("pendingMoveNotice") && window.item("pendingMoveNotice")->isVisible());
        QVERIFY2(window.item("pendingMoveNotice")->property("body").toString().contains(disk),
                 qPrintable(window.item("pendingMoveNotice")->property("body").toString()));
        // The folder in use works.
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->allowedActions().contains(int(Backend::Action::Install)));
        if (forget) {
            window.click("pendingMoveNoticeAction");
            QTRY_VERIFY(window.object->findChild<QObject *>("forgetMoveDialog")->property("opened").toBool());
            QVERIFY(window.object->findChild<QObject *>("forgetMoveDialog")->property("details").toString().contains(disk));
            QMetaObject::invokeMethod(window.object->findChild<QObject *>("forgetMoveDialog"), "confirmed");
            QTRY_VERIFY_WITH_TIMEOUT(!state.pendingMove(), 10000);
            QVERIFY(!locations::readSaved(locations::defaultSettingsPath()).move);
            // What it left stays where it was.
            QVERIFY(!QDir(disk + "-away").entryList({".Tavern.tavern-move-*"}, QDir::Dirs | QDir::Hidden).isEmpty());
        } else {
            QVERIFY(QDir().rmdir(disk));
            QVERIFY(QFile::rename(disk + "-away", disk));
            QTRY_VERIFY_WITH_TIMEOUT(!state.pendingMove(), 10000);
            QVERIFY(!locations::readSaved(locations::defaultSettingsPath()).move);
            QCOMPARE(QDir(disk).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList());
        }
        QTRY_VERIFY(!window.item("pendingMoveNotice")->isVisible());
        QCOMPARE(state.current(), first);
        QCOMPARE(readFile(first + "/game-home/notes.txt"), QByteArray("kept"));
    }

    // The folder the settings name is missing: the window
    // says so, offers nothing that would fill an empty place, takes back
    // only the folder it chose, or starts over when asked.
    void aMissingFolderIsFoundOrReplacedInTheWindow_data()
    {
        QTest::addColumn<bool>("replace");
        QTest::newRow("found at another place") << false;
        QTest::newRow("started over") << true;
    }

    void aMissingFolderIsFoundOrReplacedInTheWindow()
    {
        QFETCH(bool, replace);
        World world;
        const FakeHome home(world.root.path());
        const QString first = world.root.filePath("games/Tavern");
        const QString moved = world.root.filePath("games/Elsewhere");
        const QString other = world.root.filePath("games/Other");
        QVERIFY(locations::chooseFolder(locations::defaultSettingsPath(), first, true).ok);
        QVERIFY(writeFile(first + "/game-home/notes.txt", "kept"));
        QVERIFY(QFile::rename(first, moved));
        QVERIFY(QDir().mkpath(other));
        auto backend = std::make_unique<RealBackend>(folderOptions(world));
        Window window;
        QVERIFY(window.load(*backend));
        backend->begin();
        app::FolderState &state = *backend->folder();
        QTRY_VERIFY_WITH_TIMEOUT(state.missing(), 10000);
        QVERIFY(backend->allowedActions().isEmpty());
        QCOMPARE(backend->primaryAction(), Backend::Action::None);
        QTRY_VERIFY(window.item("findFolderButton") && window.item("findFolderButton")->isVisible());
        QVERIFY(window.item("startOverButton")->isVisible());
        QVERIFY(!window.item("actions")->isVisible());
        QCOMPARE(window.text("headline"), QString("The Tavern folder is missing"));
        QTest::qWait(300);
        QVERIFY(!QFileInfo::exists(first));
        if (!replace) {
            // Another folder is not the one it chose.
            state.findMissingUrl(QUrl::fromLocalFile(other));
            QTRY_COMPARE_WITH_TIMEOUT(state.failure(), QString("not-the-missing-folder"), 10000);
            QVERIFY(state.missing());
            QTRY_VERIFY(window.item("missingError")->isVisible());
            state.findMissingUrl(QUrl::fromLocalFile(moved));
            QTRY_VERIFY_WITH_TIMEOUT(!state.missing(), 10000);
            QCOMPARE(state.current(), moved);
            QCOMPARE(readFile(moved + "/game-home/notes.txt"), QByteArray("kept"));
        } else {
            window.click("startOverButton");
            QTRY_VERIFY(window.object->findChild<QObject *>("startOverDialog")->property("opened").toBool());
            QVERIFY(window.object->findChild<QObject *>("startOverDialog")->property("body").toString().contains("downloaded again"));
            window.object->findChild<QObject *>("startOverDialog")->setProperty("visible", false);
            state.replaceMissingUrl(QUrl::fromLocalFile(other));
            QTRY_VERIFY_WITH_TIMEOUT(!state.missing(), 10000);
            QCOMPARE(state.current(), other);
            QVERIFY(QFileInfo::exists(other + "/.tavern-folder"));
            QCOMPARE(readFile(moved + "/game-home/notes.txt"), QByteArray("kept"));
        }
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QVERIFY(backend->allowedActions().contains(int(Backend::Action::Install)));
        QTRY_VERIFY(window.item("actions")->isVisible());
    }

    // The look for a newer Tavern, as a Tavern started from an AppImage
    // does it (the program sets releaseChecks): the local server stands in
    // for GitHub's API.
    void aNewerTavernIsShownFromTheServer()
    {
        World world;
        const QByteArray path = "/" + releasecheck::latestReleasePath(releasecheck::builtInProject()).toLatin1();
        world.server.route(path, Script{200, "{\"tag_name\": \"v99.0.0\", \"html_url\": \"https:\\/\\/elsewhere.example\\/tavern.AppImage\"}"});
        const QString record = world.root.filePath(QStringLiteral("state/tavern/release-check.json"));
        const auto options = [&] {
            RealBackend::Options options = world.options();
            options.releaseChecks = true;
            options.releaseWatch.check.apiBase = world.server.base();
            options.releaseWatch.recordPath = record;
            options.releaseWatch.startDelay = std::chrono::milliseconds(200);
            return options;
        };
        auto backend = std::make_unique<RealBackend>(options());
        backend->begin();
        QTRY_VERIFY(backend->tavernReleaseChecks());
        QTRY_COMPARE_WITH_TIMEOUT(backend->newerTavernVersion(), QString("99.0.0"), 10000);
        QCOMPARE(world.server.hitCount(path), 1);
        // The page is built under the project's address; the answer's own
        // address is not used.
        QCOMPARE(backend->newerTavernPage().toString(), releasecheck::builtInProject().page.toString() + "/releases/tag/v99.0.0");
        QFile file(record);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray recorded = file.readAll();
        QVERIFY(recorded.contains("\"latest\": \"99.0.0\""));
        QVERIFY(!recorded.contains("elsewhere"));
        file.close();
        // Nothing in the Tavern folder.
        QVERIFY(!QFileInfo::exists(world.root.filePath("data/tavern/release-check.json")));

        // Not now is remembered across a restart, and the restart asks
        // nothing: the last check was today.
        backend->dismissTavernRelease();
        QCOMPARE(backend->newerTavernVersion(), QString());
        QTRY_VERIFY(backend->idle());
        backend.reset();
        backend = std::make_unique<RealBackend>(options());
        backend->begin();
        QTRY_VERIFY(backend->releaseWatch());
        QTest::qWait(600);
        QCOMPARE(backend->newerTavernVersion(), QString());
        QCOMPARE(world.server.hitCount(path), 1);
        QTRY_VERIFY(backend->idle());
    }

    // The program sets releaseChecks for an AppImage and a system package;
    // without it (a build of the sources) nothing is asked.
    void withoutReleaseChecksNothingIsAsked()
    {
        World world;
        const QByteArray path = "/" + releasecheck::latestReleasePath(releasecheck::builtInProject()).toLatin1();
        world.server.route(path, Script{200, R"({"tag_name": "v99.0.0"})"});
        RealBackend::Options options = world.options();
        options.releaseWatch.check.apiBase = world.server.base();
        options.releaseWatch.recordPath = world.root.filePath(QStringLiteral("state/tavern/release-check.json"));
        options.releaseWatch.startDelay = std::chrono::milliseconds(0);
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        QTRY_COMPARE_WITH_TIMEOUT(backend->installState(), Backend::InstallState::NotInstalled, 10000);
        QTest::qWait(500);
        QVERIFY(!backend->tavernReleaseChecks());
        QVERIFY(!backend->releaseWatch());
        QCOMPARE(world.server.hitCount(path), 0);
        QVERIFY(!QFileInfo::exists(world.root.filePath(QStringLiteral("state"))));
        QTRY_VERIFY(backend->idle());
    }

    // The window's Update Tavern through the real engine (src/selfupdate),
    // for a file run without installing it: the release's file, checked
    // against its SHA256SUMS, lands next to the running one, the old file
    // stays, and the window then waits to restart into the new one. The
    // local server stands in for GitHub; the update's own tests
    // (tests/selfupdate) cover the installed copy and every refusal.
    void tavernUpdatesItselfThroughTheEngine()
    {
        World world;
        const QString downloads = world.root.filePath(QStringLiteral("Downloads"));
        QDir().mkpath(downloads);
        QByteArray old("\x7f" "ELF\x02\x01\x01\x00" "AI\x02", 11);
        old += QByteArray(2000, 'o');
        QFile running(downloads + QStringLiteral("/Tavern-0.1.2-x86_64.AppImage"));
        QVERIFY(running.open(QIODevice::WriteOnly));
        running.write(old);
        running.close();
        QByteArray image("\x7f" "ELF\x02\x01\x01\x00" "AI\x02", 11);
        image += QByteArray(300000, 'n');
        const QString name = QStringLiteral("Tavern-0.1.3-x86_64.AppImage");
        const QByteArray sums = QCryptographicHash::hash(image, QCryptographicHash::Sha256).toHex() + "  " + name.toUtf8() + '\n';
        const QString repository = world.server.base().toString() + QStringLiteral("/acc/repo");
        const QString base = repository + QStringLiteral("/releases/download/v0.1.3/");
        const QJsonArray assets{QJsonObject{{"name", name}, {"size", double(image.size())}, {"browser_download_url", base + name}},
                                QJsonObject{{"name", "SHA256SUMS"}, {"size", double(sums.size())}, {"browser_download_url", base + "SHA256SUMS"}}};
        world.server.route("/repos/acc/repo/releases/latest",
                           Script{200, QJsonDocument(QJsonObject{{"tag_name", "v0.1.3"}, {"assets", assets}}).toJson()});
        world.server.route("/acc/repo/releases/download/v0.1.3/SHA256SUMS", Script{200, sums});
        world.server.route("/acc/repo/releases/download/v0.1.3/" + name.toUtf8(), Script{200, image});

        RealBackend::Options options = world.options();
        options.selfInstall = true;
        options.selfInstallPlaces = selfinstall::Places::under(world.root.filePath(QStringLiteral("home")));
        selfinstall::Running file;
        file.image = QFileInfo(running.fileName()).canonicalFilePath();
        file.version = QStringLiteral("0.1.2");
        file.program = file.image;
        options.selfInstallRunning = file;
        options.selfUpdate = true;
        selfupdate::Origins origins;
        origins.project = releasecheck::ProjectAddress{QUrl(repository), QStringLiteral("acc"), QStringLiteral("repo")};
        origins.apiBase = world.server.base();
        origins.loopbackHttp = true;
        options.selfUpdateOrigins = origins;
        options.selfUpdateWork = world.root.filePath(QStringLiteral("cache/self-update"));
        // The test never quits the application: the restart stays pending.
        options.restartDelay = std::chrono::hours(1);
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        app::TavernUpdate *update = backend->tavernUpdate();
        QTRY_COMPARE_WITH_TIMEOUT(update->mode(), app::TavernUpdate::Mode::Beside, 10000);
        QCOMPARE(update->besideFolder(), locations::shownPath(QFileInfo(downloads).canonicalFilePath()));
        update->setOffered(QStringLiteral("0.1.3"));
        QSignalSpy restart(update, &app::TavernUpdate::restartWanted);
        update->start();
        QCOMPARE(update->stage(), app::TavernUpdate::Stage::Working);
        QTRY_COMPARE_WITH_TIMEOUT(update->stage(), app::TavernUpdate::Stage::Done, 20000);
        QCOMPARE(update->step(), app::TavernUpdate::Step::Restarting);
        QCOMPARE(restart.size(), 1);
        QCOMPARE(update->bytesDone(), double(image.size()));
        QFile placed(downloads + u'/' + name);
        QVERIFY(placed.open(QIODevice::ReadOnly));
        QCOMPARE(placed.readAll(), image);
        QVERIFY(QFileInfo(placed).isExecutable());
        QVERIFY(running.open(QIODevice::ReadOnly));
        QCOMPARE(running.readAll(), old);
        QCOMPARE(QDir(world.root.filePath(QStringLiteral("cache/self-update"))).entryList(QDir::Files), QStringList());
        // Meanwhile the game's actions wait.
        QVERIFY(!backend->allows(Backend::Action::Install));
        QTRY_VERIFY(backend->idle());
    }

    void theSettingOffAsksNothing()
    {
        World world;
        const QByteArray path = "/" + releasecheck::latestReleasePath(releasecheck::builtInProject()).toLatin1();
        world.server.route(path, Script{200, R"({"tag_name": "v99.0.0"})"});
        QDir().mkpath(QFileInfo(world.settingsPath()).absolutePath());
        QFile settings(world.settingsPath());
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(R"({"format": 1, "tavernReleaseNotice": false})");
        settings.close();
        RealBackend::Options options = world.options();
        options.releaseChecks = true;
        options.releaseWatch.check.apiBase = world.server.base();
        options.releaseWatch.recordPath = world.root.filePath(QStringLiteral("state/tavern/release-check.json"));
        options.releaseWatch.startDelay = std::chrono::milliseconds(0);
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        QTRY_VERIFY(backend->releaseWatch());
        QTest::qWait(500);
        QCOMPARE(world.server.hitCount(path), 0);
        QCOMPARE(backend->newerTavernVersion(), QString());
        // Switched on: the check follows.
        QVERIFY(backend->settings()->change(Settings::Field::TavernReleaseNotice, true).ok());
        QTRY_COMPARE_WITH_TIMEOUT(backend->newerTavernVersion(), QString("99.0.0"), 10000);
        QCOMPARE(world.server.hitCount(path), 1);
        QTRY_VERIFY(backend->idle());
    }

    // "Check for Tavern updates" in the real window on the real engine, with
    // the daily check switched off: the press asks the local server at
    // once while the button waits, the answer offers the newer version and
    // leaves the switch off, presses within the next minute send nothing,
    // and the good answer counts as the day's check once the switch is on.
    void checkingByHandAsksAtMostOnceAMinute()
    {
        World world;
        const QByteArray path = "/" + releasecheck::latestReleasePath(releasecheck::builtInProject()).toLatin1();
        Script slow{200, R"({"tag_name": "v99.0.0"})"};
        slow.headerDelayMs = 800;
        world.server.route(path, slow);
        QDir().mkpath(QFileInfo(world.settingsPath()).absolutePath());
        QFile settings(world.settingsPath());
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(R"({"format": 1, "tavernReleaseNotice": false})");
        settings.close();
        QDateTime now(QDate(2026, 12, 6), QTime(12, 0), QTimeZone::UTC);
        RealBackend::Options options = world.options();
        options.releaseChecks = true;
        options.releaseWatch.check.apiBase = world.server.base();
        options.releaseWatch.recordPath = world.root.filePath(QStringLiteral("state/tavern/release-check.json"));
        options.releaseWatch.startDelay = std::chrono::milliseconds(0);
        options.releaseWatch.longestSleep = std::chrono::milliseconds(50);
        options.releaseWatch.clock = [&now] { return now; };
        auto backend = std::make_unique<RealBackend>(std::move(options));
        backend->begin();
        Window window;
        QVERIFY(window.load(*backend));
        QTRY_VERIFY(backend->releaseWatch());
        QTRY_VERIFY(backend->tavernReleaseChecks());
        QTest::qWait(300);
        QCOMPARE(world.server.hitCount(path), 0);

        QTest::keyClick(window.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(window.item("settingsPage") && window.item("settingsPage")->isVisible());
        QQuickItem *button = window.item("tavernCheckButton");
        QVERIFY(button && button->isVisible());
        QVERIFY(QMetaObject::invokeMethod(window.item("settingsPage"), "reveal", Q_ARG(QVariant, QVariant::fromValue(button))));
        QTest::qWait(500);
        window.click("tavernCheckButton");
        QTRY_COMPARE(backend->tavernCheck(), Backend::TavernCheck::Asking);
        QVERIFY(!button->isEnabled());
        QCOMPARE(window.text("tavernCheckButton"), QString("Checking…"));
        // While it waits, presses send nothing more.
        window.click("tavernCheckButton");
        backend->checkTavernNow();
        QTRY_COMPARE_WITH_TIMEOUT(backend->tavernCheck(), Backend::TavernCheck::Newer, 10000);
        QCOMPARE(world.server.hitCount(path), 1);
        QCOMPARE(backend->tavernCheckVersion(), QString("99.0.0"));
        QCOMPARE(window.item("tavernCheckRow")->property("label").toString(), QString("A new version is out: Tavern 99.0.0."));
        QVERIFY(button->isEnabled());
        // Offered as the daily check's find would be, with the switch off.
        QCOMPARE(backend->newerTavernVersion(), QString("99.0.0"));
        QVERIFY(!backend->settings()->tavernReleaseNotice());

        // Within the minute: the same answer, nothing asked.
        now = now.addSecs(50);
        window.click("tavernCheckButton");
        QTest::qWait(300);
        QCOMPARE(backend->tavernCheck(), Backend::TavernCheck::Newer);
        QCOMPARE(world.server.hitCount(path), 1);
        // After it, asked again: now this Tavern is the newest.
        world.server.route(path, Script{200, QByteArray("{\"tag_name\": \"v") + tavern::version + "\"}"});
        now = now.addSecs(15);
        window.click("tavernCheckButton");
        QTRY_COMPARE_WITH_TIMEOUT(backend->tavernCheck(), Backend::TavernCheck::Newest, 10000);
        QCOMPARE(world.server.hitCount(path), 2);
        QCOMPARE(window.item("tavernCheckRow")->property("label").toString(), QString("You have the newest Tavern."));
        QCOMPARE(backend->newerTavernVersion(), QString());

        // The good answer was the day's check: switched on, the daily
        // check waits for tomorrow, then asks as before.
        QVERIFY(backend->settings()->change(Settings::Field::TavernReleaseNotice, true).ok());
        QTest::qWait(400);
        QCOMPARE(world.server.hitCount(path), 2);
        now = now.addDays(1);
        QTRY_COMPARE_WITH_TIMEOUT(world.server.hitCount(path), 2 + 1, 10000);
        QTRY_VERIFY(backend->idle());
    }

    void locationsFollowXdg()
    {
        const QByteArray config = qgetenv("XDG_CONFIG_HOME"), data = qgetenv("XDG_DATA_HOME"), cache = qgetenv("XDG_CACHE_HOME");
        qputenv("XDG_CONFIG_HOME", "/x/config");
        qputenv("XDG_DATA_HOME", "/x/data");
        qputenv("XDG_CACHE_HOME", "relative/is/ignored");
        QCOMPARE(app::defaultSettingsPath(), QString("/x/config/tavern/settings.json"));
        QCOMPARE(locations::defaultSettingsPath(), QString("/x/config/tavern/settings.json"));
        QCOMPARE(locations::legacyFolder(), QString("/x/data/tavern"));
        const locations::Places legacy = locations::legacyPlaces();
        QCOMPARE(legacy.gameDirectory, QString("/x/data/tavern/hearthstone"));
        QCOMPARE(legacy.gameHome, QString("/x/data/tavern/game-home"));
        QCOMPARE(legacy.store, QDir::cleanPath(QDir::homePath() + "/.cache/tavern/store"));
        const locations::Layout given =
            locations::resolve(locations::Overrides{"/x/config/s.json", "/games/tavern", "/games/hs", {}, {}, {}});
        QCOMPARE(given.places.gameDirectory, QString("/games/hs"));
        QCOMPARE(given.places.gameHome, QString("/games/tavern/game-home"));
        QCOMPARE(given.places.store, QString("/games/tavern/store"));
        qputenv("XDG_CONFIG_HOME", config);
        qputenv("XDG_DATA_HOME", data);
        qputenv("XDG_CACHE_HOME", cache);
    }
};

int main(int argc, char **argv)
{
    // Nothing reaches the desktop this runs from: no window, no session
    // services.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    // Qt WebEngine's GPU side (the login page) looks for a display of its
    // own (EGL, GLX): without these it finds none.
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qunsetenv("QT_STYLE_OVERRIDE");
    qunsetenv("QT_IM_MODULE");
    qunsetenv("QT_SCALE_FACTOR");
    // As `tavern open`: the login library, and Qt WebEngine with it, before
    // the application exists.
    QString error;
    std::unique_ptr<app::LoginLibrary> library = app::LoginLibrary::load(QStringLiteral(TAVERN_BUILD_ROOT "/libtavern-login.so"), &error);
    if (!library)
        qFatal("%s", qPrintable(error));
    library->prepareProcess();
    loginLibrary = library.get();
    QGuiApplication app(argc, argv);
    loginLibrary->bridge().registerQmlTypes();
    RealBackendTests tests;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_realbackend.moc"
