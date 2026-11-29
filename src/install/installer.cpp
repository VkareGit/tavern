// SPDX-License-Identifier: GPL-3.0-or-later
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
#include <sys/xattr.h>
#include <unistd.h>

#include "clientconfig.h"
#include "dirhandle.h"
#include "preflight.h"
#include "tokenplace.h"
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
    // The game directory's name in its parent, for the calls through the
    // parent's handle.
    QByteArray gameName;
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

// A directory's identity: it survives renames, so the tree a transaction
// replaces is recognised wherever it went (next/ after the exchange,
// previous/ between the fallback's renames).
struct TreeId {
    quint64 device = 0;
    quint64 inode = 0;
    bool operator==(const TreeId &other) const { return device == other.device && inode == other.inode; }
};

// The side directory's record of the one transaction that may have work in
// it (task 67, review draft 35): S/transaction.json, written before the
// transaction makes anything in S and removed after its clean-up. Recovery
// acts on what is in S only when this record names this game directory and
// the tree in question carries the record's identity: the staged tree its
// staging marker's transaction, the replaced tree its directory identity,
// leftovers of a removal the transaction in their name. Anything else is
// left as it is and the run stops with an error naming it.
struct SideRecord {
    QString game;
    QString installId;
    QString transaction;
    std::optional<TreeId> replaces;
};

constexpr char sideRecordName[] = "transaction.json";
constexpr char discardPrefix[] = "discard-";
constexpr char incomingPrefix[] = "incoming-";
// The staged tree's record of every file placed with proven content: one
// line per file, "<device> <inode> <size> <mtimeNs> <md5> <path>", so a
// resume keeps a staged file only while it is the same inode, size and time
// (task 67, review draft 44); anything else is hashed again.
constexpr char placedJournalName[] = "placed.log";

Error ioError(const QString &message)
{
    return makeError(ErrorKind::Io, message);
}

QString randomId()
{
    return QStringLiteral("%1").arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0'));
}

std::optional<TreeId> treeIdAt(int directory, const QByteArray &name)
{
    struct stat status{};
    if (!fs::statAt(directory, name, status) || !S_ISDIR(status.st_mode))
        return std::nullopt;
    return TreeId{quint64(status.st_dev), quint64(status.st_ino)};
}

QJsonObject recordJson(const SideRecord &record)
{
    QJsonObject json{{QStringLiteral("format"), 1},
                     {QStringLiteral("kind"), QStringLiteral("tavern-transaction")},
                     {QStringLiteral("game"), record.game},
                     {QStringLiteral("installId"), record.installId},
                     {QStringLiteral("transaction"), record.transaction}};
    if (record.replaces)
        json.insert(QStringLiteral("replaces"), QJsonObject{{QStringLiteral("device"), QString::number(record.replaces->device)},
                                                            {QStringLiteral("inode"), QString::number(record.replaces->inode)}});
    return json;
}

// nullopt when there is none; an error when one is there but broken.
Result<std::optional<SideRecord>> readSideRecord(int side, const QString &where)
{
    struct stat status{};
    if (!fs::statAt(side, sideRecordName, status))
        return std::optional<SideRecord>();
    if (!S_ISREG(status.st_mode) || status.st_size > 64 * 1024)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not a transaction record").arg(where));
    const fs::Fd fd(::openat(side, sideRecordName, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    QByteArray bytes(64 * 1024 + 1, Qt::Uninitialized);
    const ssize_t got = fd.valid() ? ::read(fd.get(), bytes.data(), std::size_t(bytes.size())) : -1;
    if (got < 0)
        return ioError(QStringLiteral("cannot read %1").arg(where));
    bytes.truncate(got);
    const QJsonObject json = QJsonDocument::fromJson(bytes).object();
    if (json.value(QLatin1String("kind")).toString() != QLatin1String("tavern-transaction") || json.value(QLatin1String("format")).toInt() != 1
        || json.value(QLatin1String("transaction")).toString().isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not a transaction record of this Tavern").arg(where));
    SideRecord record;
    record.game = json.value(QLatin1String("game")).toString();
    record.installId = json.value(QLatin1String("installId")).toString();
    record.transaction = json.value(QLatin1String("transaction")).toString();
    if (json.contains(QLatin1String("replaces"))) {
        const QJsonObject replaces = json.value(QLatin1String("replaces")).toObject();
        bool deviceOk = false, inodeOk = false;
        const quint64 device = replaces.value(QLatin1String("device")).toString().toULongLong(&deviceOk);
        const quint64 inode = replaces.value(QLatin1String("inode")).toString().toULongLong(&inodeOk);
        if (!deviceOk || !inodeOk)
            return makeError(ErrorKind::Malformed, QStringLiteral("%1 names no valid replaced tree").arg(where));
        record.replaces = TreeId{device, inode};
    }
    return std::optional<SideRecord>(record);
}

Status writeSmallFileAt(int directory, const QByteArray &name, const QByteArray &bytes, const QString &where)
{
    const QByteArray part = name + ".tavern-part";
    ::unlinkat(directory, part.constData(), 0);
    fs::Fd fd(::openat(directory, part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644));
    if (!fd.valid())
        return fs::ioError(QStringLiteral("cannot create %1").arg(where), errno);
    qsizetype done = 0;
    while (done < bytes.size()) {
        const ssize_t wrote = ::write(fd.get(), bytes.constData() + done, std::size_t(bytes.size() - done));
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote < 0) {
            const int error = errno;
            ::unlinkat(directory, part.constData(), 0);
            return fs::ioError(QStringLiteral("cannot write %1").arg(where), error);
        }
        done += wrote;
    }
    if (::fsync(fd.get()) != 0 || ::renameat(directory, part.constData(), directory, name.constData()) != 0) {
        const int error = errno;
        ::unlinkat(directory, part.constData(), 0);
        return fs::ioError(QStringLiteral("cannot write %1").arg(where), error);
    }
    return fs::syncHandle(directory, where);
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
    if (const Status allowed = checkNotHomeOrRoot(game, QStringLiteral("game directory")); !allowed)
        return allowed.error();
    Paths paths;
    paths.game = game;
    paths.parent = info.absolutePath();
    paths.gameName = QFile::encodeName(name);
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
    // The side directory is reached through a handle and must be a real
    // directory: a link there would carry the lock and the staged tree
    // somewhere else.
    const FileStat side = statPath(paths.side);
    if (side.exists && !side.directory)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("%1 is in the way of Tavern's side directory (%2); move it away")
                             .arg(paths.side, side.symlink ? QStringLiteral("a symbolic link") : QStringLiteral("not a directory")));
    return paths;
}

// The store and the game must stay apart (task 67, review draft 34): the
// store may not be the game directory, its parent or a directory holding
// them, nor lie inside the game directory or its side directory.
Status checkStoreApart(const Paths &paths, const QString &store)
{
    if (isSameOrInside(store, paths.game) || isSameOrInside(store, paths.side))
        return makeError(ErrorKind::Unsupported, QStringLiteral("the store %1 cannot lie inside the game directory %2 or beside it in %3")
                                                     .arg(store, paths.game, paths.side));
    if (isSameOrInside(paths.parent, store))
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("the store %1 cannot be the game directory's parent %2 or a directory holding it").arg(store, paths.parent));
    return {};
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

QString describe(const QList<QByteArray> &names)
{
    QStringList list;
    for (const QByteArray &name : names)
        list.append(QFile::decodeName(name));
    return list.join(QLatin1String(", "));
}

// Renames a tree of S to discard-<transaction> and deletes it, so a removal
// killed half way leaves a name bound to the transaction that made it.
Status discardAt(int side, const QByteArray &name, const QString &transaction, const QString &sidePath)
{
    const QByteArray discard = QByteArray(discardPrefix) + QFile::encodeName(transaction);
    if (::renameat(side, name.constData(), side, discard.constData()) != 0 && errno != ENOENT)
        return fs::ioError(QStringLiteral("cannot set %1/%2 aside").arg(sidePath, QFile::decodeName(name)), errno);
    return fs::removeAt(side, discard, sidePath + u'/' + QFile::decodeName(discard));
}

// The recovery rules of installer.h, with the lock held (task 67: every
// step on a tree first proves the tree is this transaction's). Returns the
// valid record when work of it remains in S.
Result<std::optional<SideRecord>> recover(const Paths &paths, int parent, int side, QStringList &notes)
{
    const auto names = fs::namesIn(side, paths.side);
    if (!names)
        return names.error();
    QList<QByteArray> work, unknown;
    for (const QByteArray &name : *names) {
        if (name == "lock" || name == sideRecordName || name == QByteArray(sideRecordName) + ".tavern-part")
            continue;
        if (name == "next" || name == "previous" || name == "cache" || name.startsWith(discardPrefix) || name.startsWith(incomingPrefix))
            work.append(name);
        else
            unknown.append(name);
    }
    if (!unknown.isEmpty())
        return makeError(ErrorKind::Unsupported, QStringLiteral("%1 holds %2, which Tavern did not make; nothing was changed. "
                                                                "Move it out of %1 and run again")
                                                     .arg(paths.side, describe(unknown)));
    const auto read = readSideRecord(side, paths.side + u'/' + QLatin1String(sideRecordName));
    if (!read)
        return read.error().within(QStringLiteral("recovery"));
    std::optional<SideRecord> record = *read;
    if (work.isEmpty()) {
        if (record)
            ::unlinkat(side, sideRecordName, 0);
        return std::optional<SideRecord>();
    }
    const auto foreign = [&](const QString &why) {
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("%1 holds %2, but %3; nothing was changed. If these are not yours, move them out of %1 and run again")
                             .arg(paths.side, describe(work), why));
    };
    if (!record)
        return foreign(QStringLiteral("there is no record of a Tavern transaction for them"));
    if (record->game != QFile::decodeName(paths.gameName))
        return foreign(QStringLiteral("its record is for the game directory '%1'").arg(record->game));
    if (const auto liveState = readInstallState(paths.game); liveState && liveState->has_value() && !(*liveState)->installId.isEmpty()
        && !record->installId.isEmpty() && (*liveState)->installId != record->installId)
        return foreign(QStringLiteral("its record is for another install (%1, the game directory's is %2)")
                           .arg(record->installId, (*liveState)->installId));

    const bool gameExists = treeIdAt(parent, paths.gameName).has_value();
    const auto previous = treeIdAt(side, "previous");
    if (!gameExists && previous) {
        if (!(record->replaces && *previous == *record->replaces))
            return foreign(QStringLiteral("previous/ is not the tree the recorded transaction replaced"));
        if (::renameat2(side, "previous", parent, paths.gameName.constData(), RENAME_NOREPLACE) != 0)
            return fs::ioError(QStringLiteral("cannot move %1 back to %2").arg(paths.previous, paths.game), errno);
        if (const Status synced = fs::syncHandle(parent, paths.parent); !synced)
            return synced.error();
        notes << QStringLiteral("rolled back an interrupted switch: %1 is the previous install again").arg(paths.game);
    }
    const auto next = treeIdAt(side, "next");
    const QString committed = stateDirectory(paths.game) + u'/' + QLatin1String(stagingMarkerName);
    if (statPath(committed).exists) {
        // The switch happened; next/ must be the tree it replaced.
        const auto marker = readStagingMarker(paths.game);
        if (!marker || marker->transaction != record->transaction)
            return foreign(QStringLiteral("the game directory carries the staging marker of another transaction"));
        if (next && !(record->replaces && *next == *record->replaces))
            return foreign(QStringLiteral("next/ is not the tree the switch replaced"));
        if (::unlink(QFile::encodeName(committed).constData()) != 0)
            return ioError(QStringLiteral("cannot delete %1").arg(committed));
        if (const Status synced = syncDirectory(stateDirectory(paths.game)); !synced)
            return synced.error();
        if (next)
            if (const Status removed = discardAt(side, "next", record->transaction, paths.side); !removed)
                return removed.error();
        notes << QStringLiteral("finished the cleanup of an install that was switched in");
    } else if (next) {
        if (record->replaces && *next == *record->replaces) {
            if (const Status removed = discardAt(side, "next", record->transaction, paths.side); !removed)
                return removed.error();
            notes << QStringLiteral("deleted a replaced tree left behind");
        } else {
            const auto marker = readStagingMarker(paths.next);
            if (!marker || marker->transaction != record->transaction)
                return foreign(QStringLiteral("next/ carries no staging marker of the recorded transaction"));
        }
    }
    if (gameExists && previous) {
        if (!(record->replaces && *previous == *record->replaces))
            return foreign(QStringLiteral("previous/ is not the tree the recorded transaction replaced"));
        if (const Status removed = discardAt(side, "previous", record->transaction, paths.side); !removed)
            return removed.error();
    }
    for (const QByteArray &name : std::as_const(work)) {
        const QByteArray prefix = name.startsWith(discardPrefix) ? QByteArray(discardPrefix)
                                  : name.startsWith(incomingPrefix) ? QByteArray(incomingPrefix)
                                                                    : QByteArray();
        struct stat there{};
        if (prefix.isEmpty() || !fs::statAt(side, name, there))
            continue;
        if (QFile::decodeName(name.mid(prefix.size())) != record->transaction)
            return foreign(QStringLiteral("%1 belongs to another transaction").arg(QFile::decodeName(name)));
        if (const Status removed = fs::removeAt(side, name, paths.side + u'/' + QFile::decodeName(name)); !removed)
            return removed.error();
    }
    return record;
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

// The paths below the game directory that Tavern writes in a launchable
// tree besides the planned files: its parts and their directories.
QStringList tavernWrites()
{
    QStringList paths;
    for (const unity::PlayerFile &file : unity::playerFiles)
        paths.append(QLatin1String(file.target));
    paths << QLatin1String(launch::pluginsDir) + QLatin1String("/x") << QLatin1String(launch::standInMarkerName)
          << QLatin1String(unity::playerMarkerName) << QLatin1String(playerIconTarget) << QStringLiteral("client.config")
          << QLatin1String(stateDirectoryName) + QLatin1String("/x");
    return paths;
}

struct JournalEntry {
    TreeId id;
    quint64 size = 0;
    qint64 mtimeNs = 0;
    Md5 md5{};
};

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
    // The directory of `path` in the staged tree, made where missing, never
    // through a link or across a mount point.
    Result<fs::Fd> stagedParent(const QString &path)
    {
        const auto [directory, name] = fs::splitLast(path);
        Q_UNUSED(name);
        return fs::makeDirectoriesBeneath(m_next.get(), directory, staged(directory));
    }

    Status checkLiveTree();
    Status beginTransaction();
    Status stageFromLive(const PlannedFile &file);
    // `fetched`: stored by this run's download (counted there), not found
    // in the store from an earlier run.
    Status placeFromStore(const Md5 &key, bool fetched);
    Status copyToRest(const QList<const PlannedFile *> &files, const QString &source);
    Status carryOver();
    Status makeParts();
    Result<InstallState> finalState();
    Status commit();
    Status takeOverAppearedGame();
    Status cleanSide();
    bool upToDate(const InstallPlan &plan);
    bool installedStandInsAreBuilt() const;
    void journal(const QString &path, const Md5 &md5);
    void readJournal();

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
    std::optional<SideRecord> m_record;
    std::vector<TreeEntry> m_liveEntries;
    QHash<QString, JournalEntry> m_journal;
    fs::Fd m_parent;
    fs::Fd m_side;
    fs::Fd m_next;
    bool m_liveExists = false;
    bool m_launchable = false;
    QList<StateFile> m_parts;
    QString m_unityVersion;
    QString m_errorKind;
};

// Before anything is staged (task 67, review drafts 36 and 42): every entry
// of the live tree is one the transaction can carry (a directory, a regular
// file, a link), on the game directory's own file system, and no link stands
// where Tavern writes (a planned file's directory, one of Tavern's parts):
// otherwise the run stops here, having changed nothing.
Status Run::checkLiveTree()
{
    m_liveEntries.clear();
    if (!m_liveExists)
        return {};
    auto entries = listTree(m_paths.game);
    if (!entries)
        return entries.error();
    const FileStat root = statPath(m_paths.game);
    QSet<QString> written;
    QStringList targets = tavernWrites();
    for (const PlannedFile &file : std::as_const(m_files))
        targets.append(file.path);
    for (const QString &target : std::as_const(targets)) {
        qsizetype slash = -1;
        while ((slash = target.indexOf(u'/', slash + 1)) >= 0)
            written.insert(target.left(slash));
        written.insert(target);
    }
    for (const TreeEntry &entry : *entries) {
        const QString where = live(entry.path);
        if (entry.path == QLatin1String(game::tokenLinkName))
            continue; // the token's own link, or a token file to adopt
        if (!entry.stat.directory && !entry.stat.regular && !entry.stat.symlink)
            return makeError(ErrorKind::Unsupported, QStringLiteral("%1 is neither a file, a directory nor a link (a pipe, a socket or a "
                                                                    "device); the install cannot carry it. Move it out of the game "
                                                                    "directory and run again; nothing was changed")
                                                         .arg(where));
        if (entry.stat.device != root.device)
            return makeError(ErrorKind::Unsupported, QStringLiteral("%1 is on another file system (a mount point inside the game "
                                                                    "directory); the install cannot carry it. Nothing was changed")
                                                         .arg(where));
        if (entry.stat.symlink && written.contains(entry.path))
            return makeError(ErrorKind::Unsupported, QStringLiteral("%1 is a symbolic link where Tavern places its files; Tavern does not "
                                                                    "write through links. Replace it with a real directory or file; "
                                                                    "nothing was changed")
                                                         .arg(where));
    }
    m_liveEntries = std::move(*entries);
    return {};
}

void Run::journal(const QString &path, const Md5 &md5)
{
    struct stat status{};
    if (::fstatat(m_next.get(), QFile::encodeName(path).constData(), &status, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(status.st_mode))
        return;
    const qint64 mtime = qint64(status.st_mtim.tv_sec) * 1'000'000'000 + qint64(status.st_mtim.tv_nsec);
    const QByteArray line = QByteArray::number(quint64(status.st_dev)) + ' ' + QByteArray::number(quint64(status.st_ino)) + ' '
                            + QByteArray::number(quint64(status.st_size)) + ' ' + QByteArray::number(mtime) + ' ' + toHex(md5).toLatin1() + ' '
                            + path.toUtf8() + '\n';
    const fs::Fd fd(fs::openBeneath(m_next.get(), QByteArray(stateDirectoryName) + '/' + placedJournalName,
                                    O_WRONLY | O_CREAT | O_APPEND, 0644));
    if (fd.valid() && ::write(fd.get(), line.constData(), std::size_t(line.size())) == line.size()) {
        m_journal.insert(path, JournalEntry{TreeId{quint64(status.st_dev), quint64(status.st_ino)}, quint64(status.st_size), mtime, md5});
    }
}

void Run::readJournal()
{
    m_journal.clear();
    const fs::Fd fd(fs::openBeneath(m_next.get(), QByteArray(stateDirectoryName) + '/' + placedJournalName, O_RDONLY));
    if (!fd.valid())
        return;
    QFile file;
    if (!file.open(fd.get(), QIODevice::ReadOnly, QFileDevice::DontCloseHandle))
        return;
    const QByteArray bytes = file.read(maxStateBytes);
    for (const QByteArray &line : bytes.split('\n')) {
        const QList<QByteArray> fields = line.split(' ');
        if (fields.size() < 6)
            continue;
        bool ok[4] = {};
        JournalEntry entry{TreeId{fields.at(0).toULongLong(&ok[0]), fields.at(1).toULongLong(&ok[1])}, fields.at(2).toULongLong(&ok[2]),
                           fields.at(3).toLongLong(&ok[3]), {}};
        const auto md5 = md5FromHex(QString::fromLatin1(fields.at(4)));
        if (!ok[0] || !ok[1] || !ok[2] || !ok[3] || !md5)
            continue;
        entry.md5 = *md5;
        qsizetype offset = 0;
        for (int i = 0; i < 5; ++i)
            offset += fields.at(i).size() + 1;
        m_journal.insert(QString::fromUtf8(line.mid(offset)), entry);
    }
}

Status Run::stageFromLive(const PlannedFile &file)
{
    auto parent = stagedParent(file.path);
    if (!parent)
        return parent.error();
    const QByteArray leaf = fs::splitLast(file.path).second;
    const FileStat source = statPath(live(file.path));
    struct stat target{};
    const bool there = fs::statAt(parent->get(), leaf, target);
    if (!(there && quint64(target.st_ino) == source.inode && quint64(target.st_dev) == source.device)) {
        if (there)
            if (const Status removed = fs::removeAt(parent->get(), leaf, staged(file.path)); !removed)
                return removed;
        if (source.mode != 0644) {
            // A new inode with the planned mode: changing the mode of a hard
            // link would change the live file before the switch.
            const auto copied = copyFile(live(file.path), staged(file.path), 0644);
            if (!copied)
                return copied.error();
        } else if (::linkat(AT_FDCWD, QFile::encodeName(live(file.path)).constData(), parent->get(), leaf.constData(), 0) != 0) {
            return fs::ioError(QStringLiteral("cannot link %1 to %2").arg(live(file.path), staged(file.path)), errno);
        }
    }
    journal(file.path, file.contentKey);
    ++m_report.linkedFromLive;
    return {};
}

Status Run::copyToRest(const QList<const PlannedFile *> &files, const QString &source)
{
    for (const PlannedFile *file : files) {
        const QString to = staged(file->path);
        if (to == source)
            continue;
        if (auto parent = stagedParent(file->path); !parent)
            return parent.error();
        const auto copied = copyFile(source, to, 0644);
        if (!copied)
            return copied.error();
        journal(file->path, file->contentKey);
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
    const PlannedFile &first = *files.front();
    auto parent = stagedParent(first.path);
    if (!parent)
        return parent.error();
    if (const Status moved = m_store->moveContent(key, parent->get(), fs::splitLast(first.path).second, 0644); !moved)
        return moved;
    journal(first.path, first.contentKey);
    if (const Status copied = copyToRest(files, staged(first.path)); !copied)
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
    const QString stateDir = QLatin1String(stateDirectoryName);
    for (const TreeEntry &entry : std::as_const(m_liveEntries)) {
        const QString &path = entry.path;
        if (path == stateDir || path.startsWith(stateDir + u'/'))
            continue;
        if (path.startsWith(QLatin1String(".tavern-unity-staging-")))
            continue;
        // The token's link is made new in every tree (tokenplace.h).
        if (path == QLatin1String(game::tokenLinkName))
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
        if (entry.stat.directory) {
            // The directory with its own mode (draft 42), and its ACLs.
            auto made = fs::makeDirectoriesBeneath(m_next.get(), path, staged(path), mode_t(entry.stat.mode));
            if (!made) {
                if (made.error().kind == ErrorKind::Io)
                    continue; // a planned file now stands where it was
                return made.error();
            }
            struct stat status{};
            if (::fstat(made->get(), &status) == 0 && (quint32(status.st_mode) & 07777) != entry.stat.mode
                && ::fchmod(made->get(), mode_t(entry.stat.mode)) != 0)
                return fs::ioError(QStringLiteral("cannot set the mode of %1").arg(staged(path)), errno);
            for (const char *acl : {"system.posix_acl_access", "system.posix_acl_default"}) {
                QByteArray value(4096, Qt::Uninitialized);
                const ssize_t length = ::lgetxattr(QFile::encodeName(live(path)).constData(), acl, value.data(), std::size_t(value.size()));
                if (length <= 0)
                    continue;
                if (::fsetxattr(made->get(), acl, value.constData(), std::size_t(length), 0) != 0)
                    return fs::ioError(QStringLiteral("cannot carry the access list of %1").arg(live(path)), errno);
            }
            continue;
        }
        const auto [directory, leafName] = fs::splitLast(path);
        auto parent = fs::openDirectoryBeneath(m_next.get(), directory, staged(directory));
        if (!parent)
            continue; // a planned file now stands where its directory was
        struct stat there{};
        if (fs::statAt(parent->get(), leafName, there))
            continue; // the planned tree or an earlier run of this one has it
        if (entry.stat.regular) {
            if (::linkat(AT_FDCWD, QFile::encodeName(live(path)).constData(), parent->get(), leafName.constData(), 0) != 0)
                return fs::ioError(QStringLiteral("cannot link %1 to %2").arg(live(path), staged(path)), errno);
        } else {
            QByteArray link(4096, Qt::Uninitialized);
            const ssize_t length = ::readlink(QFile::encodeName(live(path)).constData(), link.data(), std::size_t(link.size()));
            if (length < 0 || length >= link.size())
                return ioError(QStringLiteral("cannot read the link %1").arg(live(path)));
            link.truncate(length);
            if (::symlinkat(link.constData(), parent->get(), leafName.constData()) != 0)
                return fs::ioError(QStringLiteral("cannot make the link %1").arg(staged(path)), errno);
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
    if (const auto names = fs::namesIn(m_next.get(), m_paths.next)) {
        for (const QByteArray &name : *names)
            if (name.startsWith(".tavern-unity-staging-"))
                if (const Status removed = fs::removeAt(m_next.get(), name, m_paths.next + u'/' + QFile::decodeName(name)); !removed)
                    return removed;
    }
    // The login token's link, in every launchable tree (tokenplace.h): the
    // token itself lives beside the game directory and no swap moves it.
    if (const game::GameStatus linked = game::placeTokenLink(m_paths.next, m_paths.game); !linked)
        return ioError(linked.failure().message);
    // Where the parts go: real directories of the staged tree (a link
    // there was refused in checkLiveTree; these calls refuse one again).
    for (const QString &target : tavernWrites())
        if (auto made = stagedParent(target); !made)
            return made.error();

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
    state.installId = m_record ? m_record->installId : QString();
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
        // Every planned file was placed with proven bytes and journalled
        // as the inode it is now (draft 44).
        const auto entry = m_journal.constFind(file.path);
        if (entry == m_journal.cend() || entry->md5 != file.contentKey || entry->id.inode != stat.inode || entry->size != stat.size
            || entry->mtimeNs != stat.mtimeNs)
            return makeError(ErrorKind::Mismatch, QStringLiteral("the staged tree is not proven: %1 was not placed by this transaction").arg(file.path));
        state.files.append(StateFile{file.path, stat.size, file.contentKey, stat.mtimeNs, stat.mode, FileOrigin::Blizzard});
    }
    state.files.append(m_parts);
    return state;
}

// A first install whose game directory appeared while it ran: the window's
// login writes the token into it (draft 43). What it holds is taken over
// when it is only the token (moved beside the directory, tokenplace.h);
// anything else stops the switch with the staged tree kept for the next run.
Status Run::takeOverAppearedGame()
{
    auto game = fs::openDirectoryBeneath(m_parent.get(), QFile::decodeName(m_paths.gameName), m_paths.game);
    if (!game)
        return game.error();
    const auto names = fs::namesIn(game->get(), m_paths.game);
    if (!names)
        return names.error();
    QList<QByteArray> other;
    for (const QByteArray &name : *names)
        if (name != game::tokenLinkName && name != QByteArray(game::tokenLinkName) + ".tavern-part")
            other.append(name);
    if (!other.isEmpty())
        return makeError(ErrorKind::Io, QStringLiteral("%1 appeared during the install and holds %2; nothing was switched in. Move it away; "
                                                       "the next run resumes")
                                            .arg(m_paths.game, describe(other)));
    if (const game::GameStatus adopted = game::adoptLegacyToken(m_paths.game); !adopted)
        return ioError(adopted.failure().message);
    for (const QByteArray &name : *names)
        ::unlinkat(game->get(), name.constData(), 0);
    if (::unlinkat(m_parent.get(), m_paths.gameName.constData(), AT_REMOVEDIR) != 0 && errno != ENOENT)
        return fs::ioError(QStringLiteral("cannot take over %1").arg(m_paths.game), errno);
    say(InstallPhase::Commit, QStringLiteral("took over the game directory the login made during the install"));
    return {};
}

Status Run::commit()
{
    say(InstallPhase::Commit, QStringLiteral("switching the new tree in"));
    // A legacy login may have written a token file into the live tree while
    // the tree was built; it goes beside the directory before the switch.
    if (m_liveExists)
        if (const game::GameStatus adopted = game::adoptLegacyToken(m_paths.game); !adopted)
            return ioError(adopted.failure().message);
    const int side = m_side.get();
    const int parent = m_parent.get();
    const QByteArray &name = m_paths.gameName;
    if (m_liveExists) {
        Status exchanged = makeError(ErrorKind::Unsupported, QStringLiteral("exchange turned off"));
        if (!m_settings.withoutExchange) {
            if (::renameat2(parent, name.constData(), side, "next", RENAME_EXCHANGE) == 0)
                exchanged = Status{};
            else if (errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP)
                exchanged = makeError(ErrorKind::Unsupported, QStringLiteral("no RENAME_EXCHANGE here"));
            else
                return fs::ioError(QStringLiteral("cannot exchange %1 and %2").arg(m_paths.game, m_paths.next), errno);
        }
        if (!exchanged) {
            // Two renames; recover() rolls back an interruption between them.
            if (::renameat2(parent, name.constData(), side, "previous", RENAME_NOREPLACE) != 0)
                return fs::ioError(QStringLiteral("cannot rename %1 to %2").arg(m_paths.game, m_paths.previous), errno);
            if (const Status stop = point(u"between-renames"); !stop)
                return stop;
            if (::renameat2(side, "next", parent, name.constData(), RENAME_NOREPLACE) != 0)
                return fs::ioError(QStringLiteral("cannot rename %1 to %2").arg(m_paths.next, m_paths.game), errno);
        }
    } else {
        int tries = 0;
        while (::renameat2(side, "next", parent, name.constData(), RENAME_NOREPLACE) != 0) {
            const int error = errno;
            if ((error != EEXIST && error != ENOTEMPTY) || ++tries > 3)
                return fs::ioError(QStringLiteral("cannot rename %1 to %2").arg(m_paths.next, m_paths.game), error);
            if (const Status taken = takeOverAppearedGame(); !taken)
                return taken;
        }
    }
    if (const Status synced = fs::syncHandle(parent, m_paths.parent); !synced)
        return synced;
    if (const Status stop = point(u"exchanged"); !stop)
        return stop;
    const QString marker = stateDirectory(m_paths.game) + u'/' + QLatin1String(stagingMarkerName);
    if (::unlink(QFile::encodeName(marker).constData()) != 0)
        return ioError(QStringLiteral("cannot delete %1").arg(marker));
    if (const Status synced = syncDirectory(stateDirectory(m_paths.game)); !synced)
        return synced;
    for (const char *tree : {"next", "previous"})
        if (const Status removed = discardAt(side, tree, m_record->transaction, m_paths.side); !removed)
            return removed;
    return point(u"cleaned");
}

// The end of a successful run, still under the lock: what is left in S was
// proven this transaction's by recover() at the start or made by this run.
Status Run::cleanSide()
{
    if (!m_side.valid())
        return {};
    const auto names = fs::namesIn(m_side.get(), m_paths.side);
    if (!names)
        return names.error();
    for (const QByteArray &name : *names) {
        if (name == "lock" || name == sideRecordName)
            continue;
        if (const Status removed = fs::removeAt(m_side.get(), name, m_paths.side + u'/' + QFile::decodeName(name)); !removed)
            return removed;
    }
    if (::unlinkat(m_side.get(), sideRecordName, 0) != 0 && errno != ENOENT)
        return fs::ioError(QStringLiteral("cannot delete %1/%2").arg(m_paths.side, QLatin1String(sideRecordName)), errno);
    return fs::syncHandle(m_side.get(), m_paths.side);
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
        if (!(hashed ? m_known->value(file.path).md5 == file.md5 : fastMatch(stat, file)) || stat.mode != file.mode)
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
    if (!installedStandInsAreBuilt())
        return false;
    // And it must start: the launch check's own definition (preflight.h)
    // of a sound install, the one tavern verify reports (drafts 39, 46).
    return launch::checkLaunchable(m_paths.game, launch::LaunchPurpose::SelfTest).launchable();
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

// A new transaction, or the resume of the recorded one when its staged
// tree is of this build for the same live tree.
Status Run::beginTransaction()
{
    const std::optional<TreeId> liveId = treeIdAt(m_parent.get(), m_paths.gameName);
    m_marker = StagingMarker{m_plan->version.buildConfig, m_settings.region, m_settings.locale, m_settings.only, randomId()};
    if (m_record && treeIdAt(m_side.get(), "next")) {
        const auto earlier = readStagingMarker(m_paths.next);
        const bool sameLive = m_record->replaces == liveId;
        if (earlier && sameLive && earlier->transaction == m_record->transaction && earlier->buildConfig == m_marker.buildConfig
            && earlier->region == m_marker.region && earlier->locale == m_marker.locale && earlier->only == m_marker.only) {
            m_marker.transaction = earlier->transaction;
            say(InstallPhase::Stage, QStringLiteral("resuming the interrupted install of this build"));
        } else if (const Status removed = discardAt(m_side.get(), "next", m_record->transaction, m_paths.side); !removed) {
            return removed;
        }
    }
    if (!treeIdAt(m_side.get(), "next")) {
        // The record first, then the tree it names.
        SideRecord record;
        record.game = QFile::decodeName(m_paths.gameName);
        record.installId = m_live && !m_live->installId.isEmpty() ? m_live->installId : (m_record ? m_record->installId : randomId());
        if (record.installId.isEmpty())
            record.installId = randomId();
        record.transaction = m_marker.transaction;
        record.replaces = liveId;
        if (const Status written = writeSmallFileAt(m_side.get(), sideRecordName, QJsonDocument(recordJson(record)).toJson(QJsonDocument::Compact),
                                                    m_paths.side + u'/' + QLatin1String(sideRecordName));
            !written)
            return written;
        m_record = record;
        const QByteArray incoming = QByteArray(incomingPrefix) + QFile::encodeName(record.transaction);
        auto made = fs::makeDirectoriesBeneath(m_side.get(), QFile::decodeName(incoming) + u'/' + QLatin1String(stateDirectoryName),
                                               m_paths.side + u'/' + QFile::decodeName(incoming));
        if (!made)
            return made.error();
        if (const Status written = writeSmallFileAt(made->get(), stagingMarkerName, QJsonDocument(markerJson(m_marker)).toJson(),
                                                    m_paths.side + u'/' + QFile::decodeName(incoming));
            !written)
            return written;
        if (::renameat2(m_side.get(), incoming.constData(), m_side.get(), "next", RENAME_NOREPLACE) != 0)
            return fs::ioError(QStringLiteral("cannot make %1").arg(m_paths.next), errno);
        if (const Status synced = fs::syncHandle(m_side.get(), m_paths.side); !synced)
            return synced;
    }
    auto next = fs::openDirectoryBeneath(m_side.get(), QStringLiteral("next"), m_paths.next);
    if (!next)
        return next.error();
    m_next = std::move(*next);
    readJournal();
    return {};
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
    const QString storeRoot = m_settings.storeRoot.isEmpty() ? defaultStoreRoot() : m_settings.storeRoot;
    if (const Status apart = checkStoreApart(m_paths, storeRoot); !apart)
        return failed(apart.error());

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
        auto parent = fs::openDirectory(m_paths.parent);
        if (!parent)
            return failed(parent.error());
        m_parent = std::move(*parent);
        if (::mkdirat(m_parent.get(), QFile::encodeName(QFileInfo(m_paths.side).fileName()).constData(), 0755) != 0 && errno != EEXIST)
            return failed(fs::ioError(QStringLiteral("cannot create %1").arg(m_paths.side), errno));
        auto side = fs::openDirectoryBeneath(m_parent.get(), QFileInfo(m_paths.side).fileName(), m_paths.side);
        if (!side)
            return failed(side.error());
        m_side = std::move(*side);
        QStringList notes;
        auto recovered = recover(m_paths, m_parent.get(), m_side.get(), notes);
        if (!recovered)
            return failed(recovered.error().within(QStringLiteral("recovery")));
        m_record = *recovered;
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

    // A dry run reads the store and never writes it (draft 45).
    auto store = m_settings.dryRun ? ObjectStore::openReadOnly(storeRoot) : ObjectStore::open(storeRoot);
    if (!store)
        return failed(store.error());
    m_store.emplace(std::move(*store));
    NetworkSourceOptions networkOptions = m_settings.network;
    networkOptions.region = m_settings.region;
    NetworkSource source(networkOptions, &*m_store);
    m_report.patchServiceAuthenticated = source.patchAuthenticated();
    if (!m_report.patchServiceAuthenticated)
        say(InstallPhase::Resolve, QStringLiteral("the patch service is plain http (%1): the build it names is not proven to be Blizzard's")
                                       .arg(source.patchService().isEmpty() ? QString() : source.patchService().front().toString()));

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
        // --- the live tree must be one the transaction can carry ---------------
        if (const Status checked = checkLiveTree(); !checked)
            return failed(checked.error());
        // A token file of the rule before tokenplace.h goes beside the
        // directory, where no swap can lose or restore it.
        if (m_liveExists)
            if (const game::GameStatus adopted = game::adoptLegacyToken(m_paths.game); !adopted)
                return failed(ioError(adopted.failure().message));
        // --- staging ---------------------------------------------------------
        if (const Status begun = beginTransaction(); !begun)
            return failed(begun.error());

        say(InstallPhase::Stage, QStringLiteral("reusing what is already on disk"));
        // What an earlier run of this transaction staged is kept only while
        // its journal line still describes it; anything else is hashed.
        QList<const PlannedFile *> toProve;
        for (const PlannedFile &file : std::as_const(m_files)) {
            const FileStat there = statPath(staged(file.path));
            const FileStat here = statPath(live(file.path));
            if (!there.exists || (here.exists && there.inode == here.inode && there.device == here.device))
                continue;
            const auto entry = m_journal.constFind(file.path);
            const bool journalled = entry != m_journal.cend() && entry->md5 == file.contentKey && entry->id.inode == there.inode
                                    && entry->id.device == there.device && entry->size == there.size && entry->mtimeNs == there.mtimeNs;
            if (there.regular && there.size == file.size && !journalled)
                toProve.append(&file);
        }
        QSet<QString> proven;
        if (!toProve.isEmpty()) {
            QStringList hashPaths;
            for (const PlannedFile *file : std::as_const(toProve))
                hashPaths.append(staged(file->path));
            const auto hashes = md5OfFiles(hashPaths, m_settings.cancel);
            if (!hashes)
                return failed(hashes.error());
            for (qsizetype i = 0; i < toProve.size(); ++i)
                if ((*hashes)[std::size_t(i)] && *(*hashes)[std::size_t(i)] == toProve.at(i)->contentKey) {
                    proven.insert(toProve.at(i)->path);
                    journal(toProve.at(i)->path, toProve.at(i)->contentKey);
                }
        }
        QList<const PlannedFile *> toHash;
        for (const PlannedFile &file : std::as_const(m_files)) {
            const FileStat there = statPath(staged(file.path));
            const FileStat here = statPath(live(file.path));
            const bool linkedToLive = there.exists && here.exists && there.inode == here.inode && there.device == here.device;
            if (there.exists && !linkedToLive) {
                const auto entry = m_journal.constFind(file.path);
                const bool journalled = entry != m_journal.cend() && entry->md5 == file.contentKey && entry->id.inode == there.inode
                                        && entry->id.device == there.device && entry->size == there.size && entry->mtimeNs == there.mtimeNs;
                if (there.regular && there.size == file.size && (journalled || proven.contains(file.path))) {
                    ++m_report.keptFromStaging;
                    continue;
                }
                if (const Status removed = removeTree(staged(file.path)); !removed)
                    return failed(removed.error());
            }
            bool isProven = false, maybe = false;
            if (here.regular && here.size == file.size) {
                const auto known = m_known ? m_known->constFind(file.path) : KnownFiles::const_iterator();
                const auto state = m_liveFiles.constFind(file.path);
                if (m_known && known != m_known->cend() && knownMatch(here, *known)) {
                    isProven = known->md5 == file.contentKey;
                } else if (state != m_liveFiles.cend()) {
                    // A changed content key means a changed file: no need to read it.
                    isProven = (*state)->md5 == file.contentKey && fastMatch(here, **state);
                    maybe = !isProven && (*state)->md5 == file.contentKey;
                } else {
                    maybe = true;
                }
            }
            if (isProven) {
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
            if (statPath(staged(file.path)).regular && m_journal.contains(file.path))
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
        // Objects of an earlier run in the store, each proven again by its
        // bytes first (draft 44): one that no longer matches its name goes
        // and is fetched like any other.
        for (const QString &hex : m_need.keys()) {
            const Md5 key = *md5FromHex(hex);
            if (!m_store->contains(StoreArea::Content, key))
                continue;
            const auto md5 = m_store->hashContent(key);
            if (!md5 || *md5 != key) {
                say(InstallPhase::Stage, QStringLiteral("the stored object %1 no longer matches its name; it is fetched again").arg(hex));
                if (const Status removed = m_store->remove(StoreArea::Content, key); !removed)
                    return failed(removed.error());
                continue;
            }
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
        // The journal belongs to the staging, not to the installed tree.
        ::unlinkat(m_next.get(), (QByteArray(stateDirectoryName) + '/' + placedJournalName).constData(), 0);
        if (const Status written = writeInstallState(m_paths.next, *state); !written)
            return failed(written.error());
        if (const Status synced = syncTree(m_paths.next); !synced)
            return failed(synced.error());
        if (const Status synced = syncFileSystem(m_paths.next); !synced)
            return failed(synced.error());
        if (const Status stop = point(u"state-written"); !stop)
            return failed(stop.error());
        m_next.reset();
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
    if (const Status cleaned = cleanSide(); !cleaned)
        return failed(cleaned.error().within(QStringLiteral("Hearthstone %1 is in %2, but the cleanup beside it failed")
                                                 .arg(m_report.version, m_paths.game)));
    m_report.elapsedMs = clock.elapsed();
    if (!m_report.upToDate)
        say(InstallPhase::Done, QStringLiteral("installed Hearthstone %1 in %2").arg(m_report.version, m_paths.game));
    m_store.reset();
    m_side.reset();
    m_parent.reset();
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
    if (!state) {
        say(QStringLiteral("the install state cannot be read (%1); checking against the current build").arg(state.error().message));
        // A broken state is damage, not an install with nothing to check
        // (draft 46); a repair writes a whole one again.
        report.installProblems.append(InstallProblem{QStringLiteral("state"), state.error().message});
    }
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
        const QString storeRoot = settings.install.storeRoot.isEmpty() ? defaultStoreRoot() : settings.install.storeRoot;
        if (const Status apart = checkStoreApart(*paths, storeRoot); !apart)
            return verifyFailed(apart.error(), cancel);
        // Without repair nothing is written, the store included (draft 45).
        auto store = settings.repair ? ObjectStore::open(storeRoot) : ObjectStore::openReadOnly(storeRoot);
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
        } else if (file.mtimeNs != -1 && stat.mode != file.mode) {
            // A lost execute bit stops the player as surely as a changed byte.
            report.problems.append(FileProblem{file.path, QStringLiteral("mode"), file.origin});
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
    // What the launch check finds is a problem of the install too: one
    // definition of "sound and can start" (preflight.h), shared with the
    // launch and the installer's up-to-date decision (drafts 39, 46).
    if (live && !live->unityVersion.isEmpty() && !isCancelled(cancel)) {
        const launch::PreflightReport preflight = launch::checkLaunchable(paths->game, launch::LaunchPurpose::SelfTest);
        for (const launch::LaunchFailure &failure : preflight.problems)
            report.installProblems.append(InstallProblem{QStringLiteral("launch:") + launch::nameOf(failure.kind), failure.message});
    }
    report.checkMs = checkClock.elapsed();

    if (!report.problems.isEmpty() || !report.installProblems.isEmpty() || report.adopted) {
        if (settings.repair) {
            say(report.adopted ? QStringLiteral("making a Tavern install of this directory")
                               : QStringLiteral("repairing %1 problems").arg(report.problems.size() + report.installProblems.size()));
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
