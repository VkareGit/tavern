#include "installer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSet>

#include <algorithm>
#include <memory>

#include <sys/stat.h>
#include <unistd.h>

#include "clientconfig.h"
#include "filetree.h"
#include "objectstore.h"
#include "playericon.h"
#include "playerfiles.h"
#include "installlock.h"
#include "monoconfig.h"
#include "standins.h"

namespace tavern::install {

namespace {

// The file that shows the selection is meant to start: the Unity version is
// read from it (src/unity/unityversion.h), and without it no part of
// Tavern's own can be made.
constexpr char launchMarkerPath[] = "Bin/Hearthstone_Data/globalgamemanagers";
constexpr qint64 maxMarkerBytes = 64 * 1024;

// What a failed download says to the caller: a disk that refused a write
// is Io, every other way the objects could not be had (the mirrors timed
// out, refused, broke the transfer or sent the wrong bytes after every
// retry) is Network, worth another run later.
ErrorKind fetchFailureKind(const QList<FetchFailure> &failures)
{
    for (const FetchFailure &failure : failures)
        if (failure.kind == net::NetError::FileError)
            return ErrorKind::Io;
    return ErrorKind::Network;
}

struct Paths {
    QString game;
    QString parent;
    QString side;
    QString next;
    QString previous;
    QString cache;
};

// A file of the live tree whose MD5 the caller already knows (tavern verify
// hashed it), valid while its size, time and inode are unchanged.
struct KnownFile {
    quint64 size = 0;
    qint64 mtimeNs = 0;
    quint64 inode = 0;
    Md5 md5{};
};
using KnownFiles = QHash<QString, KnownFile>;

struct StagingMarker {
    Md5 buildConfig{};
    QString region;
    QString locale;
    QStringList only;
    QString transaction;
};

Error ioError(const QString &message)
{
    return makeError(ErrorKind::Io, message);
}

QString randomId()
{
    return QStringLiteral("%1").arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0'));
}

Result<Paths> resolvePaths(const QString &gameDir)
{
    if (gameDir.isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("no game directory given"));
    const QString game = QDir::cleanPath(QDir(gameDir).absolutePath());
    const QFileInfo info(game);
    const QString name = info.fileName();
    if (name.isEmpty() || game == QLatin1String("/"))
        return makeError(ErrorKind::Malformed, QStringLiteral("'%1' cannot be a game directory").arg(gameDir));
    Paths paths;
    paths.game = game;
    paths.parent = info.absolutePath();
    // The lock lives there too, so its path has one definition.
    paths.side = launch::sideDirectoryOf(game);
    paths.next = paths.side + QLatin1String("/next");
    paths.previous = paths.side + QLatin1String("/previous");
    paths.cache = paths.side + QLatin1String("/cache");
    const FileStat stat = statPath(game);
    if (stat.symlink)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("%1 is a symbolic link; give the directory it points to").arg(game));
    if (stat.exists && !stat.directory)
        return makeError(ErrorKind::Io, QStringLiteral("%1 exists and is not a directory").arg(game));
    if (stat.exists) {
        const FileStat parent = statPath(paths.parent);
        if (parent.device != stat.device)
            return makeError(ErrorKind::Unsupported,
                             QStringLiteral("%1 is a mount point; the install is switched in by renaming it, so give a "
                                            "directory inside it")
                                 .arg(game));
    }
    return paths;
}

QJsonObject markerJson(const StagingMarker &marker)
{
    return QJsonObject{{QStringLiteral("buildConfig"), toHex(marker.buildConfig)},
                       {QStringLiteral("region"), marker.region},
                       {QStringLiteral("locale"), marker.locale},
                       {QStringLiteral("only"), QJsonArray::fromStringList(marker.only)},
                       {QStringLiteral("transaction"), marker.transaction}};
}

std::optional<StagingMarker> readStagingMarker(const QString &tree)
{
    QFile file(stateDirectory(tree) + u'/' + QLatin1String(stagingMarkerName));
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxMarkerBytes)
        return std::nullopt;
    const QJsonObject root = QJsonDocument::fromJson(file.read(maxMarkerBytes)).object();
    const auto key = md5FromHex(root.value(QLatin1String("buildConfig")).toString());
    if (!key)
        return std::nullopt;
    StagingMarker marker;
    marker.buildConfig = *key;
    marker.region = root.value(QLatin1String("region")).toString();
    marker.locale = root.value(QLatin1String("locale")).toString();
    for (const QJsonValue &value : root.value(QLatin1String("only")).toArray())
        marker.only.append(value.toString());
    marker.transaction = root.value(QLatin1String("transaction")).toString();
    if (marker.transaction.isEmpty())
        return std::nullopt;
    return marker;
}

bool stagingMarkerExists(const QString &tree)
{
    return statPath(stateDirectory(tree) + u'/' + QLatin1String(stagingMarkerName)).exists;
}

// The recovery rules of installer.h, with the lock held.
Status recover(const Paths &paths, QStringList &notes)
{
    if (!statPath(paths.game).exists && statPath(paths.previous).directory) {
        if (const Status back = renameNoReplace(paths.previous, paths.game); !back)
            return back;
        notes << QStringLiteral("rolled back an interrupted switch: %1 is the previous install again").arg(paths.game);
    }
    const QString committed = stateDirectory(paths.game) + u'/' + QLatin1String(stagingMarkerName);
    if (statPath(committed).exists) {
        // The switch happened; whatever is in next/ is the old tree.
        if (::unlink(QFile::encodeName(committed).constData()) != 0)
            return ioError(QStringLiteral("cannot delete %1").arg(committed));
        if (const Status synced = syncDirectory(stateDirectory(paths.game)); !synced)
            return synced;
        if (const Status removed = removeTree(paths.next); !removed)
            return removed;
        notes << QStringLiteral("finished the cleanup of an install that was switched in");
    } else if (statPath(paths.next).exists && !stagingMarkerExists(paths.next)) {
        if (const Status removed = removeTree(paths.next); !removed)
            return removed;
        notes << QStringLiteral("deleted a replaced tree left behind");
    }
    return removeTree(paths.previous);
}

bool matchesOnly(const QString &path, const QStringList &only)
{
    if (only.isEmpty())
        return true;
    return std::any_of(only.begin(), only.end(), [&path](const QString &prefix) { return path.startsWith(prefix); });
}

bool fastMatch(const FileStat &stat, const StateFile &file)
{
    return stat.regular && stat.size == file.size && stat.mtimeNs == file.mtimeNs;
}

bool knownMatch(const FileStat &stat, const KnownFile &known)
{
    return stat.regular && stat.size == known.size && stat.mtimeNs == known.mtimeNs && stat.inode == known.inode;
}

class Run {
public:
    Run(const InstallSettings &settings, const KnownFiles *known) : m_settings(settings), m_known(known) {}

    InstallOutcome execute();

private:
    InstallOutcome failed(const Error &error)
    {
        InstallOutcome outcome;
        outcome.error = error;
        outcome.errorKind = m_errorKind;
        outcome.cancelled = isCancelled(m_settings.cancel);
        return outcome;
    }
    // A failure of the launch area, with its kind and what to do.
    Error launchError(const launch::LaunchFailure &failure)
    {
        m_errorKind = launch::nameOf(failure.kind);
        const ErrorKind kind = failure.kind == launch::LaunchError::FileError ? ErrorKind::Io
                               : failure.kind == launch::LaunchError::StandInsOutdated ? ErrorKind::Mismatch
                                                                                       : ErrorKind::Ambiguous;
        return makeError(kind, failure.action.isEmpty() ? failure.message : failure.message + QLatin1String(". ") + failure.action);
    }
    void say(InstallPhase phase, const QString &message)
    {
        if (m_settings.onEvent)
            m_settings.onEvent(InstallEvent{phase, message});
    }
    Status point(QStringView name)
    {
        if (isCancelled(m_settings.cancel))
            return makeError(ErrorKind::Io, QStringLiteral("cancelled"));
        if (m_settings.checkpoint)
            return m_settings.checkpoint(name);
        return {};
    }
    QString staged(const QString &path) const { return m_paths.next + u'/' + path; }
    QString live(const QString &path) const { return m_paths.game + u'/' + path; }

    Status stageFromLive(const PlannedFile &file);
    // `fetched`: stored by this run's download (counted there), not found
    // in the store from an earlier run.
    Status placeFromStore(const Md5 &key, bool fetched);
    Status copyToRest(const QList<const PlannedFile *> &files, const QString &source);
    Status carryOver();
    Status makeParts();
    Result<InstallState> finalState();
    Status commit();
    bool upToDate(const InstallPlan &plan);
    bool installedStandInsAreBuilt() const;

    const InstallSettings &m_settings;
    const KnownFiles *m_known = nullptr;
    Paths m_paths;
    InstallReport m_report;
    std::optional<InstallState> m_live;
    QHash<QString, const StateFile *> m_liveFiles;
    std::optional<ObjectStore> m_store;
    std::optional<InstallPlan> m_plan;
    QList<PlannedFile> m_files;
    QSet<QString> m_planned;
    // Objects still to be placed, by content key, with the paths they go to.
    QHash<QString, QList<const PlannedFile *>> m_need;
    StagingMarker m_marker;
    bool m_liveExists = false;
    bool m_launchable = false;
    QList<StateFile> m_parts;
    QString m_unityVersion;
    QString m_errorKind;
};

Status Run::stageFromLive(const PlannedFile &file)
{
    const QString to = staged(file.path);
    if (const Status made = makeDirectories(QFileInfo(to).absolutePath()); !made)
        return made;
    const FileStat target = statPath(to);
    const FileStat source = statPath(live(file.path));
    if (!(target.exists && target.inode == source.inode && target.device == source.device)) {
        if (target.exists)
            if (const Status removed = removeTree(to); !removed)
                return removed;
        if (const Status linked = linkFile(live(file.path), to); !linked)
            return linked;
    }
    if (source.mode != 0644 && ::chmod(QFile::encodeName(to).constData(), 0644) != 0)
        return ioError(QStringLiteral("cannot set the mode of %1").arg(to));
    ++m_report.linkedFromLive;
    return {};
}

Status Run::copyToRest(const QList<const PlannedFile *> &files, const QString &source)
{
    for (const PlannedFile *file : files) {
        const QString to = staged(file->path);
        if (to == source)
            continue;
        if (const Status made = makeDirectories(QFileInfo(to).absolutePath()); !made)
            return made;
        const auto copied = copyFile(source, to, 0644);
        if (!copied)
            return copied.error();
        ++m_report.copiedLocally;
    }
    return {};
}

Status Run::placeFromStore(const Md5 &key, bool fetched)
{
    const QString hex = toHex(key);
    const QList<const PlannedFile *> files = m_need.take(hex);
    if (files.isEmpty())
        return {};
    const QString first = staged(files.front()->path);
    if (const Status made = makeDirectories(QFileInfo(first).absolutePath()); !made)
        return made;
    if (const Status moved = moveFile(m_store->pathOf(StoreArea::Content, key), first, 0644); !moved)
        return moved;
    if (const Status copied = copyToRest(files, first); !copied)
        return copied;
    // The first path got the store's object; the rest are counted as copies.
    if (!fetched)
        ++m_report.fromStore;
    return point(u"placed");
}

Status Run::carryOver()
{
    if (!m_liveExists)
        return {};
    auto entries = listTree(m_paths.game);
    if (!entries)
        return entries.error();
    const QString stateDir = QLatin1String(stateDirectoryName);
    for (const TreeEntry &entry : *entries) {
        const QString &path = entry.path;
        if (path == stateDir || path.startsWith(stateDir + u'/'))
            continue;
        if (path.startsWith(QLatin1String(".tavern-unity-staging-")))
            continue;
        if (m_planned.contains(path))
            continue;
        if (const auto it = m_liveFiles.constFind(path); it != m_liveFiles.cend()) {
            const StateFile &file = **it;
            if (file.origin == FileOrigin::Blizzard) {
                // In the old build, not in this one: it left the manifest.
                ++m_report.removed;
                continue;
            }
            // What tavern verify found by hashing overrides the recorded
            // size and time (a changed byte under an unchanged time).
            const bool hashed = m_known && m_known->contains(path) && knownMatch(entry.stat, m_known->value(path));
            const bool intact = hashed ? m_known->value(path).md5 == file.md5 : fastMatch(entry.stat, file);
            // The player's files go to ensurePlayer as they are: it checks
            // them against its own marker, Mono's config without the dllmap
            // block, so a config that only lost or changed its block is kept
            // and nothing is downloaded again; a really damaged file it
            // replaces. Every other damaged part is made again below.
            const bool player = file.origin == FileOrigin::UnityPlayer || file.origin == FileOrigin::MonoConfig;
            if (!intact && !player)
                continue;
        }
        const QString to = staged(path);
        const FileStat there = statPath(to);
        if (entry.stat.directory) {
            if (!there.exists)
                if (const Status made = makeDirectories(to); !made)
                    return made;
            continue;
        }
        if (there.exists)
            continue; // the planned tree or an earlier run of this one has it
        if (!statPath(QFileInfo(to).absolutePath()).directory)
            continue; // a planned file now stands where its directory was
        if (entry.stat.regular) {
            if (const Status linked = linkFile(live(path), to); !linked)
                return linked;
        } else if (entry.stat.symlink) {
            QByteArray link(4096, Qt::Uninitialized);
            const ssize_t length = ::readlink(QFile::encodeName(live(path)).constData(), link.data(), std::size_t(link.size()));
            if (length < 0 || length >= link.size())
                return ioError(QStringLiteral("cannot read the link %1").arg(live(path)));
            link.truncate(length);
            if (::symlink(link.constData(), QFile::encodeName(to).constData()) != 0)
                return ioError(QStringLiteral("cannot make the link %1").arg(to));
        } else {
            continue; // a socket or a pipe the game left: not carried
        }
        ++m_report.carried;
    }
    return {};
}

Status Run::makeParts()
{
    m_parts.clear();
    if (!m_launchable) {
        m_report.partsSkipped = true;
        say(InstallPhase::Parts, QStringLiteral("the selection leaves out the game's data; no Unity player, stand-ins or client.config"));
        return {};
    }
    // A crash inside ensurePlayer leaves its staging directory behind.
    for (const QString &name : QDir(m_paths.next).entryList({QStringLiteral(".tavern-unity-staging-*")}, QDir::AllEntries | QDir::Hidden))
        if (const Status removed = removeTree(m_paths.next + u'/' + name); !removed)
            return removed;

    say(InstallPhase::Player, QStringLiteral("Unity player"));
    unity::EnsureOptions unityOptions = m_settings.unity;
    unityOptions.cancel = m_settings.cancel;
    const auto userLog = m_settings.unity.log;
    unityOptions.log = [this, userLog](const QString &line) {
        if (userLog)
            userLog(line);
        say(InstallPhase::Player, line);
    };
    // The player's own crash points, through the installer's.
    unityOptions.checkpoint = [this](QStringView name) { return point(name); };
    unityOptions.progress = [this](qint64 done, qint64 total) {
        if (m_settings.onEvent) {
            InstallEvent event{InstallPhase::Player, {}, true};
            event.bytesDone = done;
            event.bytesTotal = total;
            m_settings.onEvent(event);
        }
    };
    const unity::EnsureOutcome player = unity::ensurePlayer(m_paths.next, m_paths.cache, unityOptions);
    if (!player.ok())
        return player.error.within(QStringLiteral("Unity player"));
    m_report.unityAction = unity::nameOf(player.report->action);
    m_report.unityVersion = player.report->version;
    m_report.unityBytesDownloaded = player.report->bytesDownloaded;
    m_unityVersion = player.report->version;
    // The end of the run removes the cache again and fails if it cannot.
    if (!player.report->cleanupWarning.isEmpty())
        say(InstallPhase::Player, player.report->cleanupWarning);
    if (const Status stop = point(u"player"); !stop)
        return stop;

    say(InstallPhase::Parts, QStringLiteral("stand-ins, client.config, icon"));
    if (m_settings.standInsDir.isEmpty())
        return makeError(ErrorKind::NotFound, QStringLiteral("no built stand-ins given (stubs/build --out DIR, then --stand-ins DIR)"));
    // The one stand-in installer (src/launch/standins.h): the libraries, the
    // dllmap block, the player marker's entry for the config, the record
    // the launch check reads. It refuses a set that leaves an import of
    // this build uncovered, before it writes anything.
    const auto standIns = launch::installStandIns(m_settings.standInsDir, m_paths.next);
    if (!standIns)
        return launchError(standIns.failure()).within(QStringLiteral("stand-ins"));
    QStringList libraries;
    for (const launch::StandInLibrary &library : standIns->installed.libraries)
        libraries.append(QLatin1String(launch::pluginsDir) + u'/' + library.file);
    m_report.standIns = libraries;
    bool icon = false;
    if (const Status written = writePlayerIcon(m_paths.next); written)
        icon = true;
    else if (written.error().kind != ErrorKind::NotFound)
        return written;
    const auto region = game::regionFromName(m_settings.region);
    if (!region)
        return makeError(ErrorKind::Unsupported, QStringLiteral("client.config: no game host for region '%1'").arg(m_settings.region));
    if (const game::GameStatus config = game::writeClientConfig(m_paths.next, *region, m_settings.locale); !config)
        return makeError(ErrorKind::Io, QStringLiteral("client.config: ") + config.failure().message);

    // The parts the state records, hashed as they are now.
    QList<std::pair<QString, FileOrigin>> parts;
    for (const unity::ExtractedFile &file : player.report->files)
        parts.append({file.target, file.target == QLatin1String(unity::monoConfigTarget) ? FileOrigin::MonoConfig : FileOrigin::UnityPlayer});
    for (const QString &library : std::as_const(libraries))
        parts.append({library, FileOrigin::StandIn});
    parts.append({QLatin1String(launch::standInMarkerName), FileOrigin::StandInRecord});
    if (icon)
        parts.append({QLatin1String(playerIconTarget), FileOrigin::PlayerIcon});
    QSet<QString> made;
    for (const auto &[path, origin] : parts) {
        const FileStat stat = statPath(staged(path));
        const auto md5 = md5OfFile(staged(path));
        if (!stat.regular || !md5)
            return ioError(QStringLiteral("%1 is missing after it was made").arg(staged(path)));
        m_parts.append(StateFile{path, stat.size, *md5, stat.mtimeNs, stat.mode, origin});
        made.insert(path);
    }
    // A part of the old install that this one no longer makes goes.
    if (m_live)
        for (const StateFile &file : m_live->files)
            if (file.origin != FileOrigin::Blizzard && !made.contains(file.path) && !m_planned.contains(file.path))
                if (const Status removed = removeTree(staged(file.path)); !removed)
                    return removed;
    return point(u"parts");
}

Result<InstallState> Run::finalState()
{
    InstallState state;
    state.generation = m_live ? m_live->generation + 1 : 1;
    state.transaction = m_marker.transaction;
    state.product = m_plan->product;
    state.region = m_settings.region;
    state.locale = m_settings.locale;
    state.version = m_plan->version.versionsName;
    state.buildId = m_plan->version.buildId;
    state.buildConfig = m_plan->version.buildConfig;
    state.cdnConfig = m_plan->version.cdnConfig;
    state.only = m_settings.only;
    state.unityVersion = m_unityVersion;
    for (const PlannedFile &file : std::as_const(m_files)) {
        const FileStat stat = statPath(staged(file.path));
        if (!stat.regular || stat.size != file.size)
            return makeError(ErrorKind::Mismatch, QStringLiteral("the staged tree is incomplete: %1 is %2")
                                                      .arg(file.path, stat.regular ? QStringLiteral("%1 bytes, not %2").arg(stat.size).arg(file.size)
                                                                                   : QStringLiteral("missing")));
        state.files.append(StateFile{file.path, stat.size, file.contentKey, stat.mtimeNs, stat.mode, FileOrigin::Blizzard});
    }
    state.files.append(m_parts);
    return state;
}

Status Run::commit()
{
    say(InstallPhase::Commit, QStringLiteral("switching the new tree in"));
    if (m_liveExists) {
        const Status exchanged = m_settings.withoutExchange
                                     ? Status(makeError(ErrorKind::Unsupported, QStringLiteral("exchange turned off")))
                                     : exchangeDirectories(m_paths.game, m_paths.next);
        if (!exchanged && exchanged.error().kind != ErrorKind::Unsupported)
            return exchanged;
        if (!exchanged) {
            // Two renames; recover() rolls back an interruption between them.
            if (const Status moved = renameNoReplace(m_paths.game, m_paths.previous); !moved)
                return moved;
            if (const Status stop = point(u"between-renames"); !stop)
                return stop;
            if (const Status moved = renameNoReplace(m_paths.next, m_paths.game); !moved)
                return moved;
        }
    } else if (const Status moved = renameNoReplace(m_paths.next, m_paths.game); !moved) {
        return moved;
    }
    if (const Status synced = syncDirectory(m_paths.parent); !synced)
        return synced;
    if (const Status stop = point(u"exchanged"); !stop)
        return stop;
    const QString marker = stateDirectory(m_paths.game) + u'/' + QLatin1String(stagingMarkerName);
    if (::unlink(QFile::encodeName(marker).constData()) != 0)
        return ioError(QStringLiteral("cannot delete %1").arg(marker));
    if (const Status synced = syncDirectory(stateDirectory(m_paths.game)); !synced)
        return synced;
    if (const Status removed = removeTree(m_paths.next); !removed)
        return removed;
    if (const Status removed = removeTree(m_paths.previous); !removed)
        return removed;
    return point(u"cleaned");
}

bool Run::upToDate(const InstallPlan &plan)
{
    if (!m_live || m_live->buildConfig != plan.version.buildConfig || m_live->region != m_settings.region
        || m_live->locale != m_settings.locale || m_live->only != m_settings.only)
        return false;
    qsizetype blizzard = 0;
    for (const StateFile &file : m_live->files) {
        const FileStat stat = statPath(live(file.path));
        const bool hashed = m_known && m_known->contains(file.path) && knownMatch(stat, m_known->value(file.path));
        if (!(hashed ? m_known->value(file.path).md5 == file.md5 : fastMatch(stat, file)))
            return false;
        if (file.origin == FileOrigin::Blizzard)
            ++blizzard;
    }
    if (blizzard != m_files.size())
        return false;
    for (const PlannedFile &file : std::as_const(m_files)) {
        const auto it = m_liveFiles.constFind(file.path);
        if (it == m_liveFiles.cend() || (*it)->md5 != file.contentKey)
            return false;
    }
    // A launchable selection needs Tavern's parts too, with the stand-ins
    // that were built: new ones (stubs/build after a game update) make a
    // transaction even when no file of the game changed.
    if (!m_launchable)
        return true;
    if (m_live->unityVersion.isEmpty())
        return false;
    return installedStandInsAreBuilt();
}

bool Run::installedStandInsAreBuilt() const
{
    if (m_settings.standInsDir.isEmpty())
        return true; // nothing to compare with; makeParts would refuse anyway
    const auto built = launch::readBuiltStandIns(m_settings.standInsDir);
    if (!built)
        return false; // let the transaction report it
    QHash<QString, QString> installed;
    bool record = false;
    for (const StateFile &file : m_live->files) {
        if (file.origin == FileOrigin::StandIn)
            installed.insert(file.path, toHex(file.md5));
        record = record || file.origin == FileOrigin::StandInRecord;
    }
    if (!record || installed.size() != qsizetype(built->libraries.size()))
        return false;
    for (const launch::StandInLibrary &library : built->libraries)
        if (installed.value(QLatin1String(launch::pluginsDir) + u'/' + library.file) != library.md5)
            return false;
    return true;
}

InstallOutcome Run::execute()
{
    QElapsedTimer clock;
    clock.start();
    auto paths = resolvePaths(m_settings.gameDir);
    if (!paths)
        return failed(paths.error());
    m_paths = *paths;
    m_report.gameDir = m_paths.game;
    m_report.dryRun = m_settings.dryRun;

    std::optional<launch::InstallLock> lock;
    if (!m_settings.dryRun) {
        if (!m_settings.lockHeld) {
            auto taken = launch::InstallLock::acquire(m_paths.game, launch::LockPurpose::Install, QStringLiteral("tavern install"));
            if (!taken)
                return failed(launchError(taken.failure()));
            lock.emplace(std::move(taken).value());
            if (lock->tookOver())
                say(InstallPhase::Resolve, QStringLiteral("took over the lock left by process %1 (%2), which is gone")
                                               .arg(lock->tookOver()->pid)
                                               .arg(launch::nameOf(lock->tookOver()->purpose)));
        }
        if (const Status made = makeDirectories(m_paths.side); !made)
            return failed(made.error());
        QStringList notes;
        if (const Status recovered = recover(m_paths, notes); !recovered)
            return failed(recovered.error().within(QStringLiteral("recovery")));
        for (const QString &note : std::as_const(notes))
            say(InstallPhase::Resolve, note);
    }
    m_liveExists = statPath(m_paths.game).directory;
    m_report.firstInstall = !m_liveExists;
    if (m_liveExists) {
        auto state = readInstallState(m_paths.game);
        if (!state)
            say(InstallPhase::Resolve, QStringLiteral("the install state cannot be read (%1); every file is checked by its bytes").arg(state.error().message));
        else
            m_live = *state;
        if (m_live)
            for (const StateFile &file : std::as_const(m_live->files))
                m_liveFiles.insert(file.path, &file);
    }

    auto store = ObjectStore::open(m_settings.storeRoot.isEmpty() ? defaultStoreRoot() : m_settings.storeRoot);
    if (!store)
        return failed(store.error());
    m_store.emplace(std::move(*store));
    NetworkSourceOptions networkOptions = m_settings.network;
    networkOptions.region = m_settings.region;
    NetworkSource source(networkOptions, &*m_store);

    say(InstallPhase::Resolve, m_settings.pinned ? QStringLiteral("build %1 (installed)").arg(m_settings.pinned->versionsName)
                                                 : QStringLiteral("asking the patch service for the %1 build").arg(m_settings.region));
    const PlanRequest request{m_settings.region, m_settings.locale};
    auto plan = m_settings.pinned ? planBuild(source, request, *m_settings.pinned) : planInstall(source, request);
    if (!plan)
        return failed(plan.error());
    m_plan = std::move(*plan);
    m_report.version = m_plan->version.versionsName;
    m_report.buildId = m_plan->version.buildId;
    m_report.buildConfig = m_plan->version.buildConfig;
    m_report.cdnConfig = m_plan->version.cdnConfig;
    m_report.planFiles = m_plan->files.size();
    m_report.planBytes = m_plan->installBytes();
    m_report.planObjects = m_plan->downloadObjects();
    m_report.planDownloadBytes = m_plan->downloadBytes();
    for (const PlannedFile &file : std::as_const(m_plan->files))
        if (matchesOnly(file.path, m_settings.only)) {
            m_files.append(file);
            m_planned.insert(file.path);
            m_report.bytes += file.size;
        }
    m_report.files = m_files.size();
    m_launchable = m_planned.contains(QLatin1String(launchMarkerPath));
    say(InstallPhase::Plan, QStringLiteral("Hearthstone %1 (build %2): %3 files, %4 bytes%5")
                                .arg(m_report.version)
                                .arg(m_report.buildId)
                                .arg(m_report.files)
                                .arg(m_report.bytes)
                                .arg(m_settings.only.isEmpty() ? QString()
                                                               : QStringLiteral(" (of %1 files, %2 bytes; only %3)")
                                                                     .arg(m_report.planFiles)
                                                                     .arg(m_report.planBytes)
                                                                     .arg(m_settings.only.join(QLatin1String(", ")))));
    if (m_settings.dryRun) {
        m_report.elapsedMs = clock.elapsed();
        return InstallOutcome{m_report, {}, false, {}};
    }

    if (upToDate(*m_plan)) {
        m_report.upToDate = true;
        say(InstallPhase::Done, QStringLiteral("already up to date"));
    } else {
        // --- staging ---------------------------------------------------------
        m_marker = StagingMarker{m_plan->version.buildConfig, m_settings.region, m_settings.locale, m_settings.only, randomId()};
        if (statPath(m_paths.next).exists) {
            const auto earlier = readStagingMarker(m_paths.next);
            if (earlier && earlier->buildConfig == m_marker.buildConfig && earlier->region == m_marker.region
                && earlier->locale == m_marker.locale && earlier->only == m_marker.only) {
                m_marker.transaction = earlier->transaction;
                say(InstallPhase::Stage, QStringLiteral("resuming the interrupted install of this build"));
            } else if (const Status removed = removeTree(m_paths.next); !removed) {
                return failed(removed.error());
            }
        }
        if (!statPath(m_paths.next).exists) {
            if (const Status made = makeDirectories(stateDirectory(m_paths.next)); !made)
                return failed(made.error());
            if (const Status written = writeFileAtomically(stateDirectory(m_paths.next) + u'/' + QLatin1String(stagingMarkerName),
                                                           QJsonDocument(markerJson(m_marker)).toJson(), 0644);
                !written)
                return failed(written.error());
        }

        say(InstallPhase::Stage, QStringLiteral("reusing what is already on disk"));
        QList<const PlannedFile *> toHash;
        for (const PlannedFile &file : std::as_const(m_files)) {
            const FileStat there = statPath(staged(file.path));
            const FileStat here = statPath(live(file.path));
            const bool linkedToLive = there.exists && here.exists && there.inode == here.inode && there.device == here.device;
            if (there.exists && !linkedToLive) {
                if (there.regular && there.size == file.size) {
                    ++m_report.keptFromStaging;
                    continue;
                }
                if (const Status removed = removeTree(staged(file.path)); !removed)
                    return failed(removed.error());
            }
            bool proven = false, maybe = false;
            if (here.regular && here.size == file.size) {
                const auto known = m_known ? m_known->constFind(file.path) : KnownFiles::const_iterator();
                const auto state = m_liveFiles.constFind(file.path);
                if (m_known && known != m_known->cend() && knownMatch(here, *known)) {
                    proven = known->md5 == file.contentKey;
                } else if (state != m_liveFiles.cend()) {
                    // A changed content key means a changed file: no need to read it.
                    proven = (*state)->md5 == file.contentKey && fastMatch(here, **state);
                    maybe = !proven && (*state)->md5 == file.contentKey;
                } else {
                    maybe = true;
                }
            }
            if (proven) {
                if (const Status linked = stageFromLive(file); !linked)
                    return failed(linked.error());
            } else if (maybe) {
                toHash.append(&file);
            } else {
                m_need[toHex(file.contentKey)].append(&file);
            }
        }
        if (!toHash.isEmpty()) {
            say(InstallPhase::Stage, QStringLiteral("checking %1 files of the existing tree by their bytes").arg(toHash.size()));
            QStringList hashPaths;
            for (const PlannedFile *file : std::as_const(toHash))
                hashPaths.append(live(file->path));
            const auto hashes = md5OfFiles(hashPaths, m_settings.cancel);
            if (!hashes)
                return failed(hashes.error());
            m_report.rehashed += toHash.size();
            for (qsizetype i = 0; i < toHash.size(); ++i) {
                const PlannedFile &file = *toHash.at(i);
                const auto &md5 = (*hashes)[std::size_t(i)];
                if (md5 && *md5 == file.contentKey) {
                    if (const Status linked = stageFromLive(file); !linked)
                        return failed(linked.error());
                } else {
                    m_need[toHex(file.contentKey)].append(&file);
                }
            }
        }
        // The same content elsewhere in the staged or the live tree.
        QHash<QString, QString> liveByContent;
        if (m_live)
            for (const StateFile &file : std::as_const(m_live->files)) {
                if (file.origin != FileOrigin::Blizzard)
                    continue;
                const FileStat stat = statPath(live(file.path));
                const bool hashed = m_known && m_known->contains(file.path) && knownMatch(stat, m_known->value(file.path));
                if (hashed ? m_known->value(file.path).md5 == file.md5 : fastMatch(stat, file))
                    liveByContent.insert(toHex(file.md5), live(file.path));
            }
        QHash<QString, QString> stagedByContent;
        for (const PlannedFile &file : std::as_const(m_files))
            if (statPath(staged(file.path)).regular)
                stagedByContent.insert(toHex(file.contentKey), staged(file.path));
        for (auto it = m_need.begin(); it != m_need.end();) {
            QString source = stagedByContent.value(it.key());
            if (source.isEmpty() || !statPath(source).regular)
                source = liveByContent.value(it.key());
            if (source.isEmpty()) {
                ++it;
                continue;
            }
            if (const Status copied = copyToRest(*it, source); !copied)
                return failed(copied.error());
            it = m_need.erase(it);
        }
        // Proven objects of an earlier run in the store.
        for (const QString &hex : m_need.keys()) {
            const Md5 key = *md5FromHex(hex);
            if (m_store->contains(StoreArea::Content, key))
                if (const Status placed = placeFromStore(key, false); !placed)
                    return failed(placed.error());
        }
        if (const Status stop = point(u"staged"); !stop)
            return failed(stop.error());

        // --- fetch --------------------------------------------------------------
        if (!m_need.isEmpty()) {
            QList<ObjectRequest> objects;
            for (auto it = m_need.cbegin(); it != m_need.cend(); ++it) {
                const PlannedFile &file = *it->front();
                objects.append(ObjectRequest{file.contentKey, file.encodingKey, file.size, file.encodedSize});
                m_report.fetchedFiles += it->size();
            }
            m_report.fetchObjects = objects.size();
            for (const ObjectRequest &object : std::as_const(objects))
                m_report.fetchBytes += object.contentSize;
            say(InstallPhase::Fetch, QStringLiteral("downloading %1 objects, %2 bytes").arg(objects.size()).arg(m_report.fetchBytes));
            auto locator = source.locateArchives(m_plan->cdnConfig.archives);
            if (!locator)
                return failed(locator.error());
            auto downloader = source.cdnDownloader();
            if (!downloader)
                return failed(downloader.error());
            auto cdnPath = source.cdnPath();
            if (!cdnPath)
                return failed(cdnPath.error());
            QList<FetchItem> items;
            for (const ObjectRequest &object : std::as_const(objects))
                items.append(locateItem(object, *locator));

            FetchOptions options = m_settings.fetch;
            options.cdnPath = *cdnPath;
            std::optional<Error> placeError;
            ContentFetcher *running = nullptr;
            options.onStored = [this, &placeError, &running](const ObjectRequest &object) {
                if (placeError)
                    return;
                if (const Status placed = placeFromStore(object.contentKey, true); !placed) {
                    placeError = placed.error();
                    if (running)
                        running->cancel();
                }
            };
            ContentFetcher fetcher(**downloader, *m_store, options);
            running = &fetcher;
            QEventLoop loop;
            FetchReport fetched;
            QObject::connect(&fetcher, &ContentFetcher::finished, &loop, [&](const FetchReport &report) {
                fetched = report;
                loop.quit();
            });
            QObject::connect(&fetcher, &ContentFetcher::progress, &loop, [this](const FetchProgress &progress) {
                if (!m_settings.onEvent)
                    return;
                InstallEvent event{InstallPhase::Fetch, {}, true};
                event.filesDone = progress.filesDone;
                event.filesTotal = progress.filesTotal;
                event.bytesDone = progress.bytesDone;
                event.bytesTotal = progress.bytesTotal;
                event.bytesReceived = progress.bytesReceived;
                m_settings.onEvent(event);
            });
            const CancelSubscription stop(m_settings.cancel, [&fetcher] { fetcher.cancel(); });
            fetcher.start(items);
            if (fetcher.running())
                loop.exec();
            running = nullptr;
            m_report.requests = fetched.requests;
            m_report.bytesReceived = fetched.progress.bytesReceived;
            if (placeError)
                return failed(*placeError);
            if (fetched.cancelled || isCancelled(m_settings.cancel))
                return failed(makeError(ErrorKind::Io, QStringLiteral("cancelled; the next run resumes")));
            if (!fetched.failures.isEmpty())
                return failed(makeError(fetchFailureKind(fetched.failures), QStringLiteral("%1 objects could not be downloaded; the first: %2 (%3)")
                                                                 .arg(fetched.failures.size())
                                                                 .arg(toHex(fetched.failures.front().contentKey), fetched.failures.front().message)));
            if (!m_need.isEmpty())
                return failed(makeError(ErrorKind::Mismatch, QStringLiteral("%1 objects were downloaded but not placed").arg(m_need.size())));
            if (const Status stop = point(u"fetched"); !stop)
                return failed(stop.error());
        }

        // --- the rest of the tree ------------------------------------------------
        if (const Status carried = carryOver(); !carried)
            return failed(carried.error());
        if (const Status stop = point(u"carried"); !stop)
            return failed(stop.error());
        if (const Status parts = makeParts(); !parts)
            return failed(parts.error());

        // --- state and switch ------------------------------------------------------
        auto state = finalState();
        if (!state)
            return failed(state.error());
        if (const Status written = writeInstallState(m_paths.next, *state); !written)
            return failed(written.error());
        if (const Status synced = syncTree(m_paths.next); !synced)
            return failed(synced.error());
        if (const Status synced = syncFileSystem(m_paths.next); !synced)
            return failed(synced.error());
        if (const Status stop = point(u"state-written"); !stop)
            return failed(stop.error());
        if (const Status committed = commit(); !committed)
            return failed(committed.error());
    }

    // --- the store keeps only this build's metadata -----------------------------
    if (const auto pruned = m_store->prune(StoreKeep{{m_plan->version.buildConfig}, {m_plan->version.cdnConfig}}); !pruned)
        return failed(pruned.error().within(QStringLiteral("store")));
    if (const auto usage = m_store->usage(); usage)
        m_report.storeContentBytes = usage->content.bytes + usage->temporary.bytes;
    // --- nothing is left beside the game directory --------------------------------
    // Still under the lock, so no other run can be using what goes. The
    // switch removed the staged tree; an up-to-date run may find one of an
    // earlier, interrupted transaction (another build, or a repair of this
    // one), which no run needs now that the game directory is complete. The
    // player's cache is empty after a successful ensurePlayer, unless an
    // earlier run was killed between placing the player and clearing it.
    for (const QString &leftover : {m_paths.next, m_paths.previous, m_paths.cache})
        if (const Status removed = removeTree(leftover); !removed)
            return failed(removed.error().within(QStringLiteral("Hearthstone %1 is in %2, but the cleanup beside it failed")
                                                     .arg(m_report.version, m_paths.game)));
    m_report.elapsedMs = clock.elapsed();
    if (!m_report.upToDate)
        say(InstallPhase::Done, QStringLiteral("installed Hearthstone %1 in %2").arg(m_report.version, m_paths.game));
    m_store.reset();
    // The release unlinks the lock and removes the side directory, now
    // empty; with lockHeld the caller's release does (tavern verify).
    lock.reset();
    return InstallOutcome{m_report, {}, false, {}};
}

InstallOutcome installWithKnown(const InstallSettings &settings, const KnownFiles *known)
{
    Run run(settings, known);
    return run.execute();
}

} // namespace

QString nameOf(InstallPhase phase)
{
    switch (phase) {
    case InstallPhase::Resolve: return QStringLiteral("resolve");
    case InstallPhase::Plan: return QStringLiteral("plan");
    case InstallPhase::Stage: return QStringLiteral("stage");
    case InstallPhase::Fetch: return QStringLiteral("fetch");
    case InstallPhase::Player: return QStringLiteral("player");
    case InstallPhase::Parts: return QStringLiteral("parts");
    case InstallPhase::Commit: return QStringLiteral("commit");
    case InstallPhase::Done: return QStringLiteral("done");
    }
    return QStringLiteral("unknown");
}

QString sideDirectory(const QString &gameDir)
{
    const auto paths = resolvePaths(gameDir);
    return paths ? paths->side : QString();
}

InstallOutcome installGame(const InstallSettings &settings)
{
    return installWithKnown(settings, nullptr);
}

// --- verify --------------------------------------------------------------------

namespace {

VerifyOutcome verifyFailed(const Error &error, const CancelToken *cancel)
{
    VerifyOutcome outcome;
    outcome.error = error;
    outcome.cancelled = isCancelled(cancel);
    return outcome;
}

} // namespace

VerifyOutcome verifyGame(const VerifySettings &settings)
{
    QElapsedTimer clock;
    clock.start();
    const CancelToken *cancel = settings.install.cancel;
    const auto paths = resolvePaths(settings.install.gameDir);
    if (!paths)
        return verifyFailed(paths.error(), cancel);
    if (!statPath(paths->game).directory)
        return verifyFailed(makeError(ErrorKind::NotFound, QStringLiteral("%1 is not a directory").arg(paths->game)), cancel);
    const auto say = [&settings](const QString &line) {
        if (settings.install.onEvent)
            settings.install.onEvent(InstallEvent{InstallPhase::Stage, line});
    };
    // A repair writes, so the whole run holds the lock; a check alone reads
    // a tree that is complete at every moment and needs none.
    std::optional<launch::InstallLock> lock;
    if (settings.repair) {
        auto taken = launch::InstallLock::acquire(paths->game, launch::LockPurpose::Repair, QStringLiteral("tavern verify"));
        if (!taken) {
            VerifyOutcome outcome;
            outcome.error = makeError(ErrorKind::Ambiguous, taken.failure().message + QLatin1String(". ") + taken.failure().action
                                                                + QLatin1String(" ('tavern verify --no-repair' checks without changing anything.)"));
            outcome.errorKind = launch::nameOf(taken.failure().kind);
            return outcome;
        }
        lock.emplace(std::move(taken).value());
        if (lock->tookOver())
            say(QStringLiteral("took over the lock left by process %1 (%2), which is gone")
                    .arg(lock->tookOver()->pid)
                    .arg(launch::nameOf(lock->tookOver()->purpose)));
    }
    VerifyReport report;
    report.gameDir = paths->game;
    auto state = readInstallState(paths->game);
    if (!state)
        say(QStringLiteral("the install state cannot be read (%1); checking against the current build").arg(state.error().message));
    const std::optional<InstallState> live = state ? *state : std::optional<InstallState>();

    // What to check: the state's files, or (no state) the planned files of
    // the build the patch service names.
    QList<StateFile> files;
    InstallSettings repair = settings.install;
    repair.lockHeld = true;
    if (live) {
        report.version = live->version;
        files = live->files;
        repair.region = live->region;
        repair.locale = live->locale;
        repair.only = live->only;
        VersionRecord version;
        version.region = live->region;
        version.buildConfig = live->buildConfig;
        version.cdnConfig = live->cdnConfig;
        version.buildId = live->buildId;
        version.versionsName = live->version;
        repair.pinned = version;
    } else {
        report.adopted = true;
        auto store = ObjectStore::open(settings.install.storeRoot.isEmpty() ? defaultStoreRoot() : settings.install.storeRoot);
        if (!store)
            return verifyFailed(store.error(), cancel);
        NetworkSourceOptions networkOptions = settings.install.network;
        networkOptions.region = settings.install.region;
        NetworkSource source(networkOptions, &*store);
        const PlanRequest request{settings.install.region, settings.install.locale};
        auto plan = settings.install.pinned ? planBuild(source, request, *settings.install.pinned) : planInstall(source, request);
        if (!plan)
            return verifyFailed(plan.error(), cancel);
        report.version = plan->version.versionsName;
        repair.pinned = plan->version;
        for (const PlannedFile &file : std::as_const(plan->files))
            if (matchesOnly(file.path, settings.install.only))
                files.append(StateFile{file.path, file.size, file.contentKey, -1, 0644, FileOrigin::Blizzard});
    }

    // --- the check ---------------------------------------------------------------
    QElapsedTimer checkClock;
    checkClock.start();
    KnownFiles known;
    QList<qsizetype> toHash;
    QList<FileStat> stats;
    stats.reserve(files.size());
    for (qsizetype i = 0; i < files.size(); ++i) {
        const StateFile &file = files.at(i);
        const FileStat stat = statPath(paths->game + u'/' + file.path);
        stats.append(stat);
        ++report.checked;
        if (!stat.exists) {
            report.problems.append(FileProblem{file.path, QStringLiteral("missing"), file.origin});
        } else if (!stat.regular) {
            report.problems.append(FileProblem{file.path, QStringLiteral("not-a-file"), file.origin});
        } else if (stat.size != file.size) {
            report.problems.append(FileProblem{file.path, QStringLiteral("size"), file.origin});
        } else if (settings.deep || stat.mtimeNs != file.mtimeNs) {
            toHash.append(i);
        } else {
            ++report.fast;
            known.insert(file.path, KnownFile{stat.size, stat.mtimeNs, stat.inode, file.md5});
        }
    }
    QStringList hashPaths;
    for (const qsizetype i : std::as_const(toHash)) {
        hashPaths.append(paths->game + u'/' + files.at(i).path);
        report.hashedBytes += files.at(i).size;
    }
    if (!toHash.isEmpty())
        say(QStringLiteral("hashing %1 files, %2 bytes").arg(toHash.size()).arg(report.hashedBytes));
    const auto hashes = md5OfFiles(hashPaths, cancel);
    if (!hashes)
        return verifyFailed(hashes.error(), cancel);
    report.hashed = toHash.size();
    QList<qsizetype> touched;
    for (qsizetype n = 0; n < toHash.size(); ++n) {
        const qsizetype i = toHash.at(n);
        const StateFile &file = files.at(i);
        const auto &md5 = (*hashes)[std::size_t(n)];
        if (!md5 || *md5 != file.md5) {
            report.problems.append(FileProblem{file.path, QStringLiteral("content"), file.origin});
            // Known bad: a repair must not trust the unchanged size and time.
            if (md5)
                known.insert(file.path, KnownFile{stats.at(i).size, stats.at(i).mtimeNs, stats.at(i).inode, *md5});
            continue;
        }
        known.insert(file.path, KnownFile{stats.at(i).size, stats.at(i).mtimeNs, stats.at(i).inode, *md5});
        if (stats.at(i).mtimeNs != file.mtimeNs) {
            ++report.touched;
            touched.append(i);
        }
    }
    report.checkMs = checkClock.elapsed();

    if (!report.problems.isEmpty() || report.adopted) {
        if (settings.repair) {
            say(report.adopted ? QStringLiteral("making a Tavern install of this directory")
                               : QStringLiteral("repairing %1 files").arg(report.problems.size()));
            const InstallOutcome repaired = installWithKnown(repair, &known);
            if (!repaired.ok()) {
                VerifyOutcome outcome;
                outcome.error = repaired.error;
                outcome.errorKind = repaired.errorKind;
                outcome.cancelled = repaired.cancelled;
                return outcome;
            }
            report.repair = repaired.report;
        }
    } else if (!touched.isEmpty() && settings.repair && live) {
        // Same bytes, new times: record the times so the next check is fast.
        InstallState refreshed = *live;
        for (const qsizetype i : std::as_const(touched))
            refreshed.files[i].mtimeNs = stats.at(i).mtimeNs;
        if (const Status written = writeInstallState(paths->game, refreshed); !written)
            return verifyFailed(written.error(), cancel);
        report.stateRefreshed = true;
    }
    report.elapsedMs = clock.elapsed();
    return VerifyOutcome{report, {}, false, {}};
}

} // namespace tavern::install
