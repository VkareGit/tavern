// SPDX-License-Identifier: GPL-3.0-or-later
// tavern-kill-test: kills `tavern install` with SIGKILL at random
// moments and checks that the game directory is always either absent, the
// complete previous build or the complete new build, and that running the
// same command again finishes the install. Run through tests/install/kill-test.
//
// What it does. Two synthetic builds of a small fake game (tests/synthetic/
// syntheticbuild.h; the second changes, removes and adds files) and a fake
// Unity release API and package are served by the local test server of
// tests/net, with a delay on every content request so a run lasts long
// enough to be hit in each of its phases. Both runs are first measured
// without a kill. Then each round, in a fresh directory:
//
//   1. a first install of build 1, killed at a moment drawn uniformly from
//      [0, its measured duration]; then
//   2. the same command again until it ends with status 0;
//   3. an update to build 2, killed the same way, and run again until done.
//
// Each round also does both steps once more in a second directory, killed
// at a named point of the transaction (TAVERN_CRASH_AT, drawn from the
// points the run passes), so moments too short to be hit by a timer (the
// player placed, its cache not yet deleted) are reached too.
//
// After every kill: the game directory is absent (only allowed before the
// first install has finished), or `tavern verify --deep --no-repair` finds
// it complete and names build 1 or build 2 (the previous or the new one),
// and it holds no half-written file (*.tavern-part) and no staging
// directory of the player; beside it there is only what a resume uses (the
// lock file, the transaction's record, the staged tree, a tree the
// transaction set aside to delete, the player's package in the cache with
// the cache's record of the install, or the cache still being made under
// its incoming- name, src/install/installer.h). After
// every finished run: `tavern verify --deep --no-repair` is clean and names
// the expected build, and nothing at all is left beside the game directory
// (no side directory, no lock, no staged tree, no cache); a violation lists
// what was found. It also counts what a kill cost: objects requested again
// beyond what an uninterrupted run requests.
//
// The process is always started by QProcess (no fork after the event loop
// exists: a forked Qt event loop breaks both processes). Every number it prints comes from outside the
// installer: the server's request log, the exit status, verify's report.

#include <QCoreApplication>
#include <QDir>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTextStream>
#include <QTimer>

#include <csignal>
#include <optional>

#include "syntheticbuild.h"
#include "testpackages.h"
#include "testserver.h"

using namespace tavern;
using namespace tavern::test;

namespace {

QTextStream out(stdout);
QTextStream err(stderr);

constexpr char unityVersion[] = "6000.3.11f1";

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
}

QByteArray unityApiPath()
{
    return "/unity/editor/release/v1/releases?version=" + QByteArray(unityVersion);
}

QByteArray unityPackagePath()
{
    return "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-" + QByteArray(unityVersion)
           + ".pkg";
}

// The fake game: what tst_install uses, with more and larger content so
// the download is most of a run, as it is for the real game.
QList<SyntheticFile> firstFiles(const SyntheticImport &import)
{
    QList<SyntheticFile> files{
        {"Hearthstone.app/Contents/Resources/Data/globalgamemanagers", serializedFile(unityVersion, 3000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll", managedAssembly({import}, 200000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/mscorlib.dll", managedAssembly({}, 90000)},
        {"Hearthstone.app/Contents/Resources/PlayerIcon.icns", icnsWith(QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray(3000, 'p'))},
        {"Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", {"OSX", "enUS", "Production"}, true},
    };
    for (int i = 0; i < 48; ++i)
        files.append({"Data/OSX/cards" + QByteArray::number(i) + ".unity3d", randomBytes(60000 + 9000 * i, quint32(100 + i)), {"OSX", "enUS", "Production"},
                      i % 3 == 0});
    return files;
}

// The update: a third of the cards changed, two removed, six added.
QList<SyntheticFile> secondFiles(const SyntheticImport &import)
{
    QList<SyntheticFile> files;
    int index = 0;
    for (const SyntheticFile &file : firstFiles(import)) {
        SyntheticFile copy = file;
        if (file.path.startsWith("Data/OSX/cards")) {
            ++index;
            if (index == 5 || index == 17)
                continue;
            if (index % 3 == 1)
                copy.content = randomBytes(file.content.size() + 777, quint32(500 + index));
        }
        if (file.path.endsWith("Assembly-CSharp.dll"))
            copy.content = managedAssembly({import}, 210000);
        files.append(copy);
    }
    for (int i = 0; i < 6; ++i)
        files.append({"Data/OSX/new" + QByteArray::number(i) + ".unity3d", randomBytes(70000, quint32(900 + i)), {"OSX", "enUS", "Production"},
                      i % 2 == 0});
    return files;
}

QList<CpioItem> playerItemsWithConfig()
{
    QList<CpioItem> items = playerItems("K");
    for (CpioItem &item : items)
        if (item.name == "./Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config")
            item.data = "<?xml version=\"1.0\"?>\n<configuration>\n\t<dllmap dll=\"i:cygwin1.dll\" target=\"libc.so.6\" os=\"!windows\" />\n"
                        "</configuration>\n";
    return items;
}

// Every path of `build`, the content ones (archives, loose objects) after a
// delay, so the download can be interrupted in the middle.
void serveSlowly(TestServer &server, const SyntheticBuild &build, int delayMs)
{
    for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
        server.route(it.key(), Script{.body = it.value()});
    for (auto it = build.objects.cbegin(); it != build.objects.cend(); ++it)
        if (it->loose)
            server.route(it->path, Script{.body = build.whole.value(it->path), .headerDelayMs = delayMs});
    for (auto it = build.archives.cbegin(); it != build.archives.cend(); ++it)
        server.route(it.key(), Script{.body = it.value(), .headerDelayMs = delayMs});
}

// Everything in `parent` except the game directory `gameName`, with the
// contents of directories, relative to `parent`.
QStringList besideTheGame(const QString &parent, const QString &gameName)
{
    QStringList found;
    const QDir games(parent);
    const auto filter = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
    for (const QFileInfo &entry : games.entryInfoList(filter, QDir::Name)) {
        if (entry.fileName() == gameName)
            continue;
        found.append(entry.fileName() + (entry.isDir() && !entry.isSymLink() ? QStringLiteral("/") : QString()));
        if (!entry.isDir() || entry.isSymLink())
            continue;
        QDirIterator inside(entry.filePath(), filter, QDirIterator::Subdirectories);
        while (inside.hasNext()) {
            const QFileInfo file(inside.next());
            found.append(games.relativeFilePath(file.filePath())
                         + (file.isDir() && !file.isSymLink() ? QStringLiteral("/") : QStringLiteral(" (%1 bytes)").arg(file.size())));
        }
    }
    found.sort();
    return found;
}

QList<QByteArray> contentPaths(const SyntheticBuild &first, const SyntheticBuild &second)
{
    QList<QByteArray> paths;
    for (const SyntheticBuild *build : {&first, &second}) {
        for (auto it = build->archives.cbegin(); it != build->archives.cend(); ++it)
            if (!paths.contains(it.key()))
                paths.append(it.key());
        for (auto it = build->objects.cbegin(); it != build->objects.cend(); ++it)
            if (it->loose && !paths.contains(it->path))
                paths.append(it->path);
    }
    return paths;
}

struct Run {
    int status = -1;
    bool crashed = false;
    bool killed = false;
    qint64 elapsedMs = 0;
    QString lastPhase = QStringLiteral("start");
    QString error;
    QString errorKind;
    QStringList notes;
    QJsonObject result;
};

// One `tavern` command; killed with SIGKILL after `killAtMs` (< 0: never).
Run runTavern(const QString &tavern, const QStringList &arguments, const QProcessEnvironment &environment, qint64 killAtMs = -1)
{
    Run run;
    QProcess process;
    process.setProcessEnvironment(environment);
    QEventLoop loop;
    QElapsedTimer clock;
    QTimer killer;
    killer.setSingleShot(true);
    killer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&killer, &QTimer::timeout, &loop, [&] {
        if (process.state() == QProcess::Running) {
            ::kill(pid_t(process.processId()), SIGKILL);
            run.killed = true;
        }
    });
    QObject::connect(&process, &QProcess::started, &loop, [&] {
        clock.start();
        if (killAtMs >= 0)
            killer.start(int(killAtMs));
    });
    QObject::connect(&process, &QProcess::finished, &loop, [&](int code, QProcess::ExitStatus status) {
        run.status = code;
        run.crashed = status == QProcess::CrashExit;
        loop.quit();
    });
    QObject::connect(&process, &QProcess::errorOccurred, &loop, [&](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            run.error = QStringLiteral("cannot start %1").arg(tavern);
            loop.quit();
        }
    });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, [&] {
        run.error = QStringLiteral("timed out");
        process.kill();
    });
    guard.start(120000);
    process.start(tavern, arguments);
    loop.exec();
    process.waitForFinished(5000);
    run.elapsedMs = clock.isValid() ? clock.elapsed() : 0;
    for (const QByteArray &line : process.readAllStandardOutput().split('\n')) {
        const QJsonObject event = QJsonDocument::fromJson(line).object();
        const QString kind = event.value(QStringLiteral("event")).toString();
        if (kind == QLatin1String("phase") || kind == QLatin1String("progress"))
            run.lastPhase = event.value(QStringLiteral("phase")).toString();
        if (kind == QLatin1String("phase") && event.value(QStringLiteral("message")).toString().startsWith(QLatin1String("took over the lock")))
            run.notes.append(QStringLiteral("lock-takeover"));
        if (kind == QLatin1String("phase") && event.value(QStringLiteral("message")).toString().startsWith(QLatin1String("resuming")))
            run.notes.append(QStringLiteral("resumed"));
        if (kind == QLatin1String("result") || (!event.isEmpty() && kind.isEmpty()))
            run.result = event;
    }
    const QJsonObject error = QJsonDocument::fromJson(process.readAllStandardError().trimmed().split('\n').last()).object();
    if (run.error.isEmpty())
        run.error = error.value(QStringLiteral("error")).toString();
    run.errorKind = error.value(QStringLiteral("kind")).toString();
    return run;
}

struct Options {
    QString tavern;
    QString standIns;
    QString work;
    int rounds = 20;
    quint32 seed = 0;
    int delayMs = 15;
    bool keep = false;
    // Every named kill at this point (TAVERN_CRASH_AT syntax) instead of a
    // drawn one: a window found once is aimed at on every round.
    QString point;
};

std::optional<Options> parseOptions(const QStringList &arguments, QString *error)
{
    Options options;
    options.seed = QRandomGenerator::system()->generate();
    for (qsizetype i = 1; i < arguments.size(); ++i) {
        const QString &name = arguments.at(i);
        if (name == QLatin1String("--keep")) {
            options.keep = true;
            continue;
        }
        if (i + 1 >= arguments.size()) {
            *error = QStringLiteral("'%1' needs a value").arg(name);
            return std::nullopt;
        }
        const QString value = arguments.at(++i);
        bool ok = true;
        if (name == QLatin1String("--tavern"))
            options.tavern = value;
        else if (name == QLatin1String("--stand-ins"))
            options.standIns = value;
        else if (name == QLatin1String("--work"))
            options.work = value;
        else if (name == QLatin1String("--rounds"))
            options.rounds = value.toInt(&ok);
        else if (name == QLatin1String("--seed"))
            options.seed = value.toUInt(&ok);
        else if (name == QLatin1String("--delay-ms"))
            options.delayMs = value.toInt(&ok);
        else if (name == QLatin1String("--point"))
            options.point = value;
        else {
            *error = QStringLiteral("unknown argument '%1'").arg(name);
            return std::nullopt;
        }
        if (!ok || options.rounds < 1) {
            *error = QStringLiteral("'%1' takes a number").arg(name);
            return std::nullopt;
        }
    }
    if (options.tavern.isEmpty() || options.standIns.isEmpty() || options.work.isEmpty()) {
        *error = QStringLiteral("--tavern BIN, --stand-ins DIR and --work DIR are required");
        return std::nullopt;
    }
    return options;
}

// The driver's work directory goes through the repository's one rule set,
// tools/workdir.py: the same allowed
// places as the scripts (under build/ or in the temporary directory, its
// physical path), positive evidence of ownership (its marker, or new or
// empty), a handle kept while it is emptied and no mount point crossed.
// `action` is claim, clean, remove (with `children`) or delete; false with
// the helper's words in `why` on a refusal.
bool workdir(const QString &action, const QString &path, QString *why, const QStringList &children = {}, QString *physical = nullptr)
{
    QProcess helper;
    QStringList arguments{QStringLiteral("-I"), QStringLiteral(TAVERN_SOURCE_ROOT "/tools/workdir.py"), action, QStringLiteral("--by"),
                          QStringLiteral("tavern-kill-test"), QStringLiteral("--within"), QStringLiteral(TAVERN_SOURCE_ROOT "/build"),
                          QStringLiteral("--within"), QDir::tempPath(), path};
    arguments += children;
    helper.start(QStringLiteral("python3"), arguments);
    if (!helper.waitForFinished(60000) || helper.exitStatus() != QProcess::NormalExit || helper.exitCode() != 0) {
        *why = QString::fromUtf8(helper.readAllStandardError()).trimmed();
        if (why->isEmpty())
            *why = QStringLiteral("tools/workdir.py did not run (%1)").arg(helper.errorString());
        return false;
    }
    if (physical)
        *physical = QString::fromUtf8(helper.readAllStandardOutput()).trimmed();
    return true;
}

// Takes `path` as the driver's own work directory and empties it (the
// marker stays), or says why not: a link in its place, something that is not
// a directory, a non-empty directory without the marker, a place outside
// build/ and the temporary directory are left as they are.
bool claimWorkDirectory(QString &path, QString *why)
{
    QString physical;
    if (!workdir(QStringLiteral("clean"), path, why, {}, &physical))
        return false;
    // Everything after goes by the physical path the helper checked.
    path = physical;
    return true;
}

class KillTest {
public:
    explicit KillTest(Options options) : m_options(std::move(options)), m_random(m_options.seed) {}

    int run();

private:
    struct Paths {
        QString game;
        QString side;
        QString store;
        QString parent;
    };
    Paths pathsOf(const QString &root) const
    {
        return Paths{root + QStringLiteral("/games/hs"), root + QStringLiteral("/games/.hs.tavern"), root + QStringLiteral("/store"),
                     root + QStringLiteral("/games")};
    }
    QStringList installArguments(const Paths &paths) const
    {
        const QString base = m_server.base().toString();
        return {QStringLiteral("install"), QStringLiteral("--json"),     QStringLiteral("--game-dir"),  paths.game,
                QStringLiteral("--store"), paths.store,                  QStringLiteral("--patch-url"), base,
                QStringLiteral("--cdn-url"), base,                       QStringLiteral("--unity-api"), base,
                QStringLiteral("--stand-ins"), m_options.standIns,       QStringLiteral("--parallel"),  QStringLiteral("4")};
    }
    // verify --deep --no-repair: the build it names, or why not.
    struct Verdict {
        bool clean = false;
        QString version;
        QString why;
    };
    Verdict verify(const Paths &paths) const;
    // The state after a kill, as a word; a violation goes to m_violations.
    QString judgeAfterKill(const Paths &paths, const QString &previous, const QString &next, const QString &context);
    int contentHits() const;
    void violation(const QString &text)
    {
        m_violations.append(text);
        out << "  VIOLATION: " << text << '\n';
        out.flush();
    }
    // The named points (installer.h) a first install or an update passes,
    // one drawn at random; "placed" with a random visit.
    QString randomPoint(bool update, int objects);
    // A run interrupted at a random moment (or at `crashAt`, a
    // TAVERN_CRASH_AT value, when it is not empty), then run again until
    // done.
    struct Step {
        Run killed;
        int reruns = 0;
        int hits = 0;
        QString state;
        Run finished;
    };
    std::optional<Step> killAndFinish(const Paths &paths, qint64 durationMs, const QString &previous, const QString &next,
                                      const QString &context, const QString &crashAt = {});

    Options m_options;
    QRandomGenerator m_random;
    TestServer m_server;
    SyntheticBuild m_first;
    SyntheticBuild m_second;
    QList<QByteArray> m_content;
    QProcessEnvironment m_environment;
    QStringList m_violations;
};

int KillTest::contentHits() const
{
    int hits = 0;
    for (const QByteArray &path : m_content)
        hits += m_server.hitCount(path);
    return hits;
}

KillTest::Verdict KillTest::verify(const Paths &paths) const
{
    const QString base = m_server.base().toString();
    const Run run = runTavern(m_options.tavern,
                              {QStringLiteral("verify"), QStringLiteral("--json"), QStringLiteral("--deep"), QStringLiteral("--no-repair"),
                               QStringLiteral("--game-dir"), paths.game, QStringLiteral("--store"), paths.store, QStringLiteral("--patch-url"), base,
                               QStringLiteral("--cdn-url"), base, QStringLiteral("--stand-ins"), m_options.standIns},
                              m_environment);
    Verdict verdict;
    verdict.version = run.result.value(QStringLiteral("version")).toString();
    const qsizetype problems = run.result.value(QStringLiteral("problems")).toArray().size();
    verdict.clean = run.status == 0 && problems == 0 && !run.result.value(QStringLiteral("adopted")).toBool();
    if (!verdict.clean)
        verdict.why = run.status != 0 && run.result.isEmpty() ? run.error
                                                               : QStringLiteral("%1 problems, adopted %2")
                                                                     .arg(problems)
                                                                     .arg(run.result.value(QStringLiteral("adopted")).toBool());
    return verdict;
}

QString KillTest::judgeAfterKill(const Paths &paths, const QString &previous, const QString &next, const QString &context)
{
    // Beside the game directory, only what a resume uses.
    static const QRegularExpression allowed(QStringLiteral(
        "^\\.hs\\.tavern/(lock \\(\\d+ bytes\\)|transaction\\.json(\\.tavern-part)? \\(\\d+ bytes\\)"
        "|(next|previous|discard-[0-9a-f]+|incoming-[0-9a-f]+)/.*|cache/|cache/install-id \\(\\d+ bytes\\)"
        "|incoming-cache-[0-9a-f]+/|incoming-cache-[0-9a-f]+/install-id(\\.tavern-part)? \\(\\d+ bytes\\)"
        "|cache/unity-player/|cache/unity-player/[^/]+/"
        "|cache/unity-player/[^/]+/[^/]+\\.pkg(\\.part)? \\(\\d+ bytes\\))?$"));
    const QStringList beside = besideTheGame(paths.parent, QFileInfo(paths.game).fileName());
    QStringList unexpected;
    for (const QString &entry : beside)
        if (!allowed.match(entry).hasMatch())
            unexpected.append(entry);
    if (!unexpected.isEmpty())
        violation(QStringLiteral("%1: after the kill, beside the game directory: %2 (all: %3)")
                      .arg(context, unexpected.join(QLatin1String(", ")), beside.join(QLatin1String(", "))));
    if (!QFileInfo(paths.game).exists()) {
        if (!previous.isEmpty())
            violation(QStringLiteral("%1: the game directory is gone though build %2 was installed").arg(context, previous));
        return QStringLiteral("absent");
    }
    QDirIterator parts(paths.game, {QStringLiteral("*.tavern-part")}, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    if (parts.hasNext())
        violation(QStringLiteral("%1: a half-written file in the game directory: %2").arg(context, parts.next()));
    QDirIterator staging(paths.game, {QStringLiteral(".tavern-unity-staging-*")}, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
                         QDirIterator::Subdirectories);
    if (staging.hasNext())
        violation(QStringLiteral("%1: the player's staging directory is in the game directory: %2").arg(context, staging.next()));
    const Verdict verdict = verify(paths);
    if (!verdict.clean) {
        violation(QStringLiteral("%1: the game directory is not a complete build: %2").arg(context, verdict.why));
        return QStringLiteral("broken");
    }
    if (verdict.version == next)
        return QStringLiteral("new");
    if (!previous.isEmpty() && verdict.version == previous)
        return QStringLiteral("previous");
    violation(QStringLiteral("%1: the game directory holds build %2, neither %3 nor %4").arg(context, verdict.version, previous, next));
    return QStringLiteral("other");
}

std::optional<KillTest::Step> KillTest::killAndFinish(const Paths &paths, qint64 durationMs, const QString &previous, const QString &next,
                                                      const QString &context, const QString &crashAt)
{
    Step step;
    const int hitsBefore = contentHits();
    if (crashAt.isEmpty()) {
        const qint64 killAt = qint64(m_random.bounded(quint32(durationMs) + 1));
        step.killed = runTavern(m_options.tavern, installArguments(paths), m_environment, killAt);
    } else {
        QProcessEnvironment environment = m_environment;
        environment.insert(QStringLiteral("TAVERN_CRASH_AT"), crashAt);
        step.killed = runTavern(m_options.tavern, installArguments(paths), environment);
        step.killed.killed = step.killed.crashed;
    }
    step.state = judgeAfterKill(paths, previous, next, context);
    // The side directory must not be needed by anyone else: the lock of a
    // killed process is free (the kernel dropped its flock).
    for (int attempt = 0; attempt < 5; ++attempt) {
        step.finished = runTavern(m_options.tavern, installArguments(paths), m_environment);
        ++step.reruns;
        if (step.finished.status == 0)
            break;
        violation(QStringLiteral("%1: the run after the kill failed (status %2, %3: %4)")
                      .arg(context)
                      .arg(step.finished.status)
                      .arg(step.finished.errorKind, step.finished.error));
    }
    if (step.finished.status != 0)
        return std::nullopt;
    step.hits = contentHits() - hitsBefore;
    const Verdict verdict = verify(paths);
    if (!verdict.clean || verdict.version != next)
        violation(QStringLiteral("%1: after the rerun: %2 (build %3, expected %4)").arg(context, verdict.why, verdict.version, next));
    const QStringList beside = besideTheGame(paths.parent, QFileInfo(paths.game).fileName());
    if (!beside.isEmpty())
        violation(QStringLiteral("%1: left beside the game directory after a finished install: %2").arg(context, beside.join(QLatin1String(", "))));
    QDirIterator staging(paths.game, {QStringLiteral(".tavern-unity-staging-*")}, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
                         QDirIterator::Subdirectories);
    if (staging.hasNext())
        violation(QStringLiteral("%1: the player's staging directory is left in the game directory: %2").arg(context, staging.next()));
    return step;
}

QString KillTest::randomPoint(bool update, int objects)
{
    QStringList points{QStringLiteral("staged"), QStringLiteral("placed"), QStringLiteral("fetched"), QStringLiteral("carried"),
                       QStringLiteral("player"), QStringLiteral("parts"), QStringLiteral("state-written"), QStringLiteral("exchanged"),
                       QStringLiteral("cleaned"), QStringLiteral("cache-record")};
    // ensurePlayer downloads only on a first install; an update carries
    // the player and passes neither.
    if (!update)
        points << QStringLiteral("player-downloaded") << QStringLiteral("player-placed");
    if (!m_options.point.isEmpty())
        return m_options.point;
    const QString point = points.at(qsizetype(m_random.bounded(quint32(points.size()))));
    if (point == QLatin1String("placed"))
        return point + QStringLiteral(":%1").arg(1 + m_random.bounded(quint32(std::max(1, objects))));
    return point;
}

int KillTest::run()
{
    // Before anything else: the work directory must be the driver's own.
    if (QString why; !claimWorkDirectory(m_options.work, &why)) {
        err << "tavern-kill-test: refusing --work " << m_options.work << ": " << why << '\n';
        return 2;
    }
    const auto import = coveredImport(m_options.standIns);
    if (!import) {
        err << "tavern-kill-test: no usable stand-ins in " << m_options.standIns << " (run bin/build)\n";
        return 2;
    }
    if (!m_server.listen()) {
        err << "tavern-kill-test: the test server cannot listen\n";
        return 2;
    }
    m_first = makeBuild(firstFiles(*import), QStringLiteral("1.0.0.100"), 100);
    m_second = makeBuild(secondFiles(*import), QStringLiteral("1.0.1.101"), 101, &m_first);
    m_content = contentPaths(m_first, m_second);
    const QByteArray package = playerPackage(playerItemsWithConfig());
    const QString url = m_server.base().toString() + QString::fromLatin1(unityPackagePath());
    m_server.route(unityApiPath(), Script{.body = apiAnswer(QLatin1String(unityVersion), url, package.size(),
                                                            QCryptographicHash::hash(package, QCryptographicHash::Md5))});
    // The package is small; the delay gives the player phase its share.
    m_server.route(unityPackagePath(), Script{.body = package, .headerDelayMs = 20 * m_options.delayMs});

    m_environment = QProcessEnvironment::systemEnvironment();
    m_environment.insert(QStringLiteral("XDG_CACHE_HOME"), m_options.work + QStringLiteral("/cache"));
    m_environment.remove(QStringLiteral("TAVERN_CRASH_AT"));
    m_environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));

    out << "tavern-kill-test: seed " << m_options.seed << ", " << m_options.rounds << " rounds, work " << m_options.work << '\n';
    out << "  build 1: " << m_first.files.size() << " files, build 2: " << m_second.files.size() << " files, " << m_options.delayMs
        << " ms per content request\n";

    // Uninterrupted runs: how long each takes and what it requests.
    const Paths calibration = pathsOf(m_options.work + QStringLiteral("/calibration"));
    serveSlowly(m_server, m_first, m_options.delayMs);
    int hits = contentHits();
    const Run firstRun = runTavern(m_options.tavern, installArguments(calibration), m_environment);
    const int firstObjects = contentHits() - hits;
    serveSlowly(m_server, m_second, m_options.delayMs);
    hits = contentHits();
    const Run updateRun = runTavern(m_options.tavern, installArguments(calibration), m_environment);
    const int updateObjects = contentHits() - hits;
    if (firstRun.status != 0 || updateRun.status != 0) {
        err << "tavern-kill-test: an uninterrupted run failed: " << firstRun.error << updateRun.error << '\n';
        return 2;
    }
    out << "  uninterrupted: first install " << firstRun.elapsedMs << " ms, " << firstObjects << " objects; update " << updateRun.elapsedMs
        << " ms, " << updateObjects << " objects\n";
    out.flush();

    QMap<QString, int> phases, states, points;
    int landed = 0, missed = 0, refetched = 0, maxRefetched = 0, takeovers = 0, resumed = 0, reruns = 0;
    const QString one = m_first.versionsName, two = m_second.versionsName;
    for (int round = 1; round <= m_options.rounds; ++round) {
        for (const bool named : {false, true}) {
            const Paths paths = pathsOf(m_options.work + QStringLiteral("/round-%1%2").arg(round).arg(named ? QStringLiteral("-points") : QString()));
            for (const bool update : {false, true}) {
                serveSlowly(m_server, update ? m_second : m_first, m_options.delayMs);
                const QString crashAt = named ? randomPoint(update, update ? updateObjects : firstObjects) : QString();
                const QString context = QStringLiteral("round %1 %2%3")
                                            .arg(round)
                                            .arg(update ? QStringLiteral("update") : QStringLiteral("first install"))
                                            .arg(named ? QStringLiteral(" (at %1)").arg(crashAt) : QString());
                const auto step = killAndFinish(paths, update ? updateRun.elapsedMs : firstRun.elapsedMs, update ? one : QString(),
                                                update ? two : one, context, crashAt);
                if (!step) {
                    out << "round " << round << ": stopped, the install could not be finished\n";
                    break;
                }
                const int extra = step->hits - (update ? updateObjects : firstObjects);
                const QString phase = step->killed.killed ? step->killed.lastPhase : QStringLiteral("after the end");
                if (step->killed.killed) {
                    ++landed;
                    if (named)
                        ++points[crashAt.section(u':', 0, 0)];
                    else
                        ++phases[phase];
                } else {
                    ++missed;
                }
                ++states[step->state];
                refetched += std::max(0, extra);
                maxRefetched = std::max(maxRefetched, extra);
                takeovers += int(step->finished.notes.count(QStringLiteral("lock-takeover")));
                resumed += int(step->finished.notes.count(QStringLiteral("resumed")));
                reruns += step->reruns;
                out << QStringLiteral("round %1 %2: %3, killed %4 at %5 ms, after the kill %6, finished in %7 run(s), %8 objects (%9 again)%10\n")
                           .arg(round, 2)
                           .arg(update ? QStringLiteral("update       ") : QStringLiteral("first install"))
                           .arg(step->killed.killed ? QStringLiteral("SIGKILL") : QStringLiteral("no kill (ended first)"))
                           .arg(step->killed.killed ? (named ? QStringLiteral("at point %1").arg(crashAt) : QStringLiteral("in %1").arg(phase))
                                                    : (named ? QStringLiteral("(point %1 not passed)").arg(crashAt) : QStringLiteral("-")))
                           .arg(step->killed.elapsedMs)
                           .arg(step->state)
                           .arg(step->reruns)
                           .arg(step->hits)
                           .arg(std::max(0, extra))
                           .arg(step->finished.notes.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(step->finished.notes.join(QLatin1String(", "))));
                out.flush();
            }
            if (QString why; !m_options.keep
                                 && !workdir(QStringLiteral("remove"), m_options.work, &why,
                                             {QDir(m_options.work).relativeFilePath(QFileInfo(paths.parent).absolutePath())}))
                err << "tavern-kill-test: " << why << '\n';
        }
    }

    QStringList phaseList, stateList, pointList;
    for (auto it = phases.cbegin(); it != phases.cend(); ++it)
        phaseList.append(QStringLiteral("%1 %2").arg(it.key()).arg(it.value()));
    for (auto it = points.cbegin(); it != points.cend(); ++it)
        pointList.append(QStringLiteral("%1 %2").arg(it.key()).arg(it.value()));
    for (auto it = states.cbegin(); it != states.cend(); ++it)
        stateList.append(QStringLiteral("%1 %2").arg(it.key()).arg(it.value()));
    out << "\nsummary: seed " << m_options.seed << ", " << m_options.rounds << " rounds, " << (landed + missed) << " runs aimed at, "
        << landed << " kills landed, " << missed << " ended before the kill\n";
    out << "  timed kills by phase: " << phaseList.join(QLatin1String(", ")) << '\n';
    out << "  kills at a named point: " << pointList.join(QLatin1String(", ")) << '\n';
    out << "  game directory after the kill: " << stateList.join(QLatin1String(", ")) << '\n';
    out << "  runs to finish: " << reruns << ", resumed a staged tree: " << resumed << ", took over a dead lock: " << takeovers << '\n';
    out << "  objects requested again: " << refetched << " in all, at most " << maxRefetched << " after one kill\n";
    out << "  violations: " << m_violations.size() << '\n';
    out.flush();
    if (QString why; !m_options.keep && m_violations.isEmpty() && !workdir(QStringLiteral("delete"), m_options.work, &why))
        err << "tavern-kill-test: " << why << '\n';
    return m_violations.isEmpty() ? 0 : 1;
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QString error;
    const auto options = parseOptions(QCoreApplication::arguments(), &error);
    if (!options) {
        err << "tavern-kill-test: " << error << '\n';
        return 2;
    }
    KillTest test(*options);
    return test.run();
}
