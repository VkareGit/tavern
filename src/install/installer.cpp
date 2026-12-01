// SPDX-License-Identifier: GPL-3.0-or-later
#include "installer.h"

#include <QCoreApplication>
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
#include <cstring>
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
// it: S/transaction.json, written before the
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
// S/incoming-cache-<transaction>: the Unity package's cache while it is
// made, with its record, before one rename gives it the name S/cache.
constexpr char incomingCachePrefix[] = "incoming-cache-";

// The transaction a discard- or incoming- name of S is bound to; empty
// for any other name. Transactions are hexadecimal (randomId), so the
// cache's "cache-" never reads as one.
QString transactionOfName(const QByteArray &name)
{
    for (const char *prefix : {incomingCachePrefix, discardPrefix, incomingPrefix})
        if (name.startsWith(prefix))
            return QFile::decodeName(name.mid(qsizetype(std::strlen(prefix))));
    return {};
}
// The staged tree's record of every file placed with proven content: one
// line per file, "<device> <inode> <size> <mtimeNs> <md5> <path>", so a
// resume keeps a staged file only while it is the same inode, size and time
// (a file changed in place keeps its name); anything else is hashed again.
constexpr char placedJournalName[] = "placed.log";

Error ioError(const QString &message)
{
    return makeError(ErrorKind::Io, message);
}

// Progress of a check. Phase Check: the files compared by size
// and time, a tick when it starts, at most one every interval while it
// runs (a clock read per file, a few dozen nanoseconds) and one when it
// ends. At each interval the event loop turns too, as md5OfFiles' waiting
// loop does, so a Ctrl+C or the window's cancel reaches the token while a
// cold disk answers thousands of lstat calls; advance() is then false.
// Phase Hash: md5OfFiles' own reports, bytes clamped to the total (a file
// that grew since it was listed must not pass 100 %).
class CheckProgress {
public:
    CheckProgress(const InstallSettings &settings, qint64 filesTotal) : m_settings(settings), m_total(filesTotal)
    {
        m_clock.start();
        send(0);
    }
    bool advance(qint64 filesDone)
    {
        if (m_clock.elapsed() < m_settings.checkProgressIntervalMs)
            return true;
        m_clock.restart();
        if (QCoreApplication::instance() != nullptr)
            QCoreApplication::processEvents();
        if (isCancelled(m_settings.cancel))
            return false;
        send(filesDone);
        return true;
    }
    void finish() { send(m_total); }

private:
    void send(qint64 filesDone)
    {
        if (!m_settings.onEvent)
            return;
        InstallEvent event{InstallPhase::Check, {}, true};
        event.filesDone = filesDone;
        event.filesTotal = m_total;
        m_settings.onEvent(event);
    }
    const InstallSettings &m_settings;
    const qint64 m_total;
    QElapsedTimer m_clock;
};

// `root`: the paths are relative to that directory handle (filetree.h,
// md5OfFilesAt); -1: they are paths.
Result<std::vector<std::optional<Md5>>> hashFiles(const InstallSettings &settings, const QStringList &paths, quint64 bytesTotal, int root = -1)
{
    HashReporting reporting;
    reporting.intervalMs = settings.checkProgressIntervalMs;
    if (settings.onEvent)
        reporting.onProgress = [&settings, files = qint64(paths.size()), bytesTotal](const HashProgress &progress) {
            InstallEvent event{InstallPhase::Hash, {}, true};
            event.filesDone = progress.filesDone;
            event.filesTotal = files;
            event.bytesDone = qint64(std::min(progress.bytesDone, bytesTotal));
            event.bytesTotal = qint64(bytesTotal);
            event.bytesReceived = event.bytesDone;
            settings.onEvent(event);
        };
    if (root >= 0)
        return md5OfFilesAt(root, paths, settings.cancel, 0, reporting);
    return md5OfFiles(paths, settings.cancel, 0, reporting);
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

// `bytes` as `directory`/`name`: written to <name>.tavern-part, flushed,
// renamed over `name`, the directory flushed. `beforeName`, when given, is
// called once the part file is flushed and before the rename (a kill point:
// an error from it stops there and leaves the part file, as a kill would).
Status writeSmallFileAt(int directory, const QByteArray &name, const QByteArray &bytes, const QString &where,
                        const std::function<Status()> &beforeName = {})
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
    if (::fsync(fd.get()) != 0) {
        const int error = errno;
        ::unlinkat(directory, part.constData(), 0);
        return fs::ioError(QStringLiteral("cannot write %1").arg(where), error);
    }
    if (beforeName)
        if (const Status stop = beforeName(); !stop)
            return stop;
    if (::renameat(directory, part.constData(), directory, name.constData()) != 0) {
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

// The store and the game must stay apart, so that cleaning one never
// removes the other: the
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

std::optional<StagingMarker> parseStagingMarker(QFile &file)
{
    if (file.size() > maxMarkerBytes)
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

std::optional<StagingMarker> readStagingMarker(const QString &tree)
{
    QFile file(stateDirectory(tree) + u'/' + QLatin1String(stagingMarkerName));
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    return parseStagingMarker(file);
}

// The staging marker of the tree open at `tree`, read through that handle:
// the marker of exactly that directory, whatever names
// it now.
std::optional<StagingMarker> readStagingMarkerAt(int tree)
{
    const fs::Fd fd(fs::openBeneath(tree, QByteArray(stateDirectoryName) + '/' + stagingMarkerName, O_RDONLY));
    QFile file;
    if (!fd.valid() || !file.open(fd.get(), QIODevice::ReadOnly, QFileDevice::DontCloseHandle))
        return std::nullopt;
    return parseStagingMarker(file);
}

std::optional<TreeId> idOf(int fd)
{
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISDIR(status.st_mode))
        return std::nullopt;
    return TreeId{quint64(status.st_dev), quint64(status.st_ino)};
}

// The Unity package's cache, S/cache, is a transaction's only with its
// proof inside: S/cache/install-id, the install id of the side record. The
// record is written into S/incoming-cache-<transaction> and flushed before
// that directory is renamed to S/cache, so no kill leaves an S/cache
// without it.
constexpr char cacheRecordName[] = "install-id";

// The identity of S/cache when it is a real directory whose record names
// `installId`; nullopt otherwise.
std::optional<TreeId> cacheOf(int side, const QString &installId)
{
    if (installId.isEmpty())
        return std::nullopt;
    const fs::Fd cache(fs::openBeneath(side, "cache", O_RDONLY | O_DIRECTORY));
    if (!cache.valid())
        return std::nullopt;
    const fs::Fd record(fs::openBeneath(cache.get(), cacheRecordName, O_RDONLY));
    if (!record.valid())
        return std::nullopt;
    QByteArray bytes(256, Qt::Uninitialized);
    const ssize_t got = ::read(record.get(), bytes.data(), std::size_t(bytes.size()));
    if (got <= 0 || QByteArrayView(bytes.constData(), got).trimmed() != installId.toUtf8())
        return std::nullopt;
    return idOf(cache.get());
}

QString describe(const QList<QByteArray> &names)
{
    QStringList list;
    for (const QByteArray &name : names)
        list.append(QFile::decodeName(name));
    return list.join(QLatin1String(", "));
}

// The same with each name as a path in `directory`.
QString describeIn(const QString &directory, const QList<QByteArray> &names)
{
    QStringList list;
    for (const QByteArray &name : names)
        list.append(directory + u'/' + QFile::decodeName(name));
    return list.join(QLatin1String(", "));
}

// Renames a tree of S to discard-<transaction> and deletes it, so a removal
// killed half way leaves a name bound to the transaction that made it.
// A discard- tree of the same transaction left by a deletion killed
// earlier is deleted first, so the rename never meets it.
Status discardAt(int side, const QByteArray &name, const QString &transaction, const QString &sidePath)
{
    const QByteArray discard = QByteArray(discardPrefix) + QFile::encodeName(transaction);
    if (const Status earlier = fs::removeAt(side, discard, sidePath + u'/' + QFile::decodeName(discard)); !earlier)
        return earlier;
    if (::renameat(side, name.constData(), side, discard.constData()) != 0 && errno != ENOENT)
        return fs::ioError(QStringLiteral("cannot set %1/%2 aside").arg(sidePath, QFile::decodeName(name)), errno);
    return fs::removeAt(side, discard, sidePath + u'/' + QFile::decodeName(discard));
}

// Empty when `tree` holds a whole install: a state that parses, and every
// file it lists there as a regular file of its size; otherwise what is not
// so, in words.
QString notAWholeInstall(const QString &tree)
{
    const auto state = readInstallState(tree);
    if (!state)
        return QStringLiteral("its install state cannot be read (%1)").arg(state.error().message);
    if (!state->has_value())
        return QStringLiteral("it has no install state");
    for (const StateFile &file : (*state)->files) {
        const FileStat stat = statPath(tree + u'/' + file.path);
        if (!stat.regular || stat.size != file.size)
            return QStringLiteral("%1 in it is not as its state records").arg(file.path);
    }
    return {};
}

// The recovery rules of installer.h, with the lock held (every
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
    if (!record) {
        // An install interrupted by a Tavern from before the record, between the two renames of its fallback switch: the
        // game directory missing, the complete previous install in
        // previous/. Moving it back changes nothing else and deletes
        // nothing; any other tree is left for the user to look at.
        struct stat probe{};
        const bool gameMissing = !fs::statAt(parent, paths.gameName, probe) && errno == ENOENT;
        if (gameMissing && work.contains("previous")) {
            const QString previousState = paths.previous + u'/' + QLatin1String(stateDirectoryName) + u'/' + QLatin1String(stateFileName);
            const QString notWhole = treeIdAt(side, "previous") ? notAWholeInstall(paths.previous) : QStringLiteral("it is not a directory");
            if (!notWhole.isEmpty())
                return makeError(ErrorKind::Unsupported,
                                 QStringLiteral("%1 is missing and %2 may be the previous install, but %3; nothing was changed. If it is "
                                                "your game, move %2 back to %1 by hand (mv '%2' '%1') and run again")
                                     .arg(paths.game, paths.previous, notWhole));
            if (::renameat2(side, "previous", parent, paths.gameName.constData(), RENAME_NOREPLACE) != 0)
                return fs::ioError(QStringLiteral("cannot move %1 back to %2").arg(paths.previous, paths.game), errno);
            if (const Status synced = fs::syncHandle(parent, paths.parent); !synced)
                return synced.error();
            notes << QStringLiteral("rolled back a switch an earlier Tavern left unfinished: %1 is the previous install again (%2 was valid)")
                         .arg(paths.game, previousState);
            work.removeAll(QByteArray("previous"));
            if (work.isEmpty())
                return std::optional<SideRecord>();
            // The staged tree of that switch: next/,
            // proven a Tavern transaction's by its staging marker, and
            // nothing else of a transaction left. It is taken over under a
            // record written now, naming the install just moved back as the
            // tree it replaces, so the steps below and the run treat it as
            // any recorded transaction's: resumed when it is of the build
            // asked for, discarded otherwise.
            QList<QByteArray> trees = work;
            trees.removeAll(QByteArrayLiteral("cache"));
            const auto staged = trees == QList<QByteArray>{QByteArrayLiteral("next")}
                                    ? fs::openDirectoryBeneath(side, QStringLiteral("next"), paths.next)
                                    : Result<fs::Fd>(makeError(ErrorKind::NotFound, QString()));
            const auto marker = staged ? readStagingMarkerAt(staged->get()) : std::nullopt;
            if (!marker)
                return makeError(ErrorKind::Unsupported,
                                 QStringLiteral("%1 is the previous install again, but %2 is left as it is: it carries no staging marker of a "
                                                "Tavern transaction. If it is not yours, move it out of %3 and run again")
                                     .arg(paths.game, describeIn(paths.side, trees), paths.side));
            SideRecord adopted;
            adopted.game = QFile::decodeName(paths.gameName);
            if (const auto liveState = readInstallState(paths.game); liveState && liveState->has_value())
                adopted.installId = (*liveState)->installId;
            if (adopted.installId.isEmpty())
                adopted.installId = randomId();
            adopted.transaction = marker->transaction;
            adopted.replaces = treeIdAt(parent, paths.gameName);
            if (const Status written = writeSmallFileAt(side, sideRecordName, QJsonDocument(recordJson(adopted)).toJson(QJsonDocument::Compact),
                                                        paths.side + u'/' + QLatin1String(sideRecordName));
                !written)
                return written.error();
            notes << QStringLiteral("took %1, the staged tree of that switch, as the interrupted install's").arg(paths.next);
            record = adopted;
        } else {
            return foreign(QStringLiteral("there is no record of a Tavern transaction for them"));
        }
    }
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
            const auto opened = fs::openDirectoryBeneath(side, QStringLiteral("next"), paths.next);
            const auto marker = opened ? readStagingMarkerAt(opened->get()) : std::nullopt;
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
        const QString transaction = transactionOfName(name);
        struct stat there{};
        if (transaction.isEmpty() || !fs::statAt(side, name, there))
            continue;
        if (transaction != record->transaction)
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

// Tavern's own files under .tavern: the state, the staging marker, the
// journal and the part files of their atomic writes. Anything else there is
// someone's and is carried like any other file.
bool isTavernStateFile(const QString &path)
{
    const QString prefix = QLatin1String(stateDirectoryName) + u'/';
    if (!path.startsWith(prefix))
        return false;
    QString name = path.mid(prefix.size());
    if (name.endsWith(QLatin1String(".tavern-part")))
        name.chop(12);
    return name == QLatin1String(stateFileName) || name == QLatin1String(stagingMarkerName) || name == QLatin1String(placedJournalName);
}

constexpr const char *accessLists[] = {"system.posix_acl_access", "system.posix_acl_default"};

// The mode and the POSIX access lists of the directory `from` onto the
// directory `to`; a list `from` does not have is removed from `to` (one it
// inherited from its parent's default list).
Status copyDirectoryAccess(int from, int to, const QString &where)
{
    struct stat source{}, target{};
    if (::fstat(from, &source) != 0 || ::fstat(to, &target) != 0)
        return fs::ioError(QStringLiteral("cannot inspect %1").arg(where), errno);
    if ((source.st_mode & 07777) != (target.st_mode & 07777) && ::fchmod(to, source.st_mode & 07777) != 0)
        return fs::ioError(QStringLiteral("cannot set the mode of %1").arg(where), errno);
    for (const char *acl : accessLists) {
        QByteArray value(4096, Qt::Uninitialized);
        const ssize_t length = ::fgetxattr(from, acl, value.data(), std::size_t(value.size()));
        if (length > 0) {
            if (::fsetxattr(to, acl, value.constData(), std::size_t(length), 0) != 0)
                return fs::ioError(QStringLiteral("cannot carry the access list of %1").arg(where), errno);
        } else if (length < 0 && errno != ENODATA && errno != ENOTSUP) {
            return fs::ioError(QStringLiteral("cannot read the access list of %1").arg(where), errno);
        } else if (::fremovexattr(to, acl) != 0 && errno != ENODATA && errno != ENOTSUP) {
            return fs::ioError(QStringLiteral("cannot clear the access list of %1").arg(where), errno);
        }
    }
    return {};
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
        outcome.action = m_errorAction;
        outcome.cancelled = isCancelled(m_settings.cancel);
        return outcome;
    }
    // A failure of the launch area, with its kind; what to do about it goes
    // to the outcome's action, for the command line only.
    Error launchError(const launch::LaunchFailure &failure)
    {
        m_errorKind = launch::nameOf(failure.kind);
        m_errorAction = failure.action;
        const ErrorKind kind = failure.kind == launch::LaunchError::FileError ? ErrorKind::Io
                               : failure.kind == launch::LaunchError::StandInsOutdated ? ErrorKind::Mismatch
                                                                                       : ErrorKind::Ambiguous;
        return makeError(kind, failure.message);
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
    // A file of the staged or the live tree as it is now, reached beneath
    // the handle on that tree (absent when the live tree is not there).
    FileStat stagedStat(const QString &path) const { return statBeneath(m_next.get(), path); }
    FileStat liveStat(const QString &path) const { return m_game.valid() ? statBeneath(m_game.get(), path) : FileStat{}; }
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
    // The same content copied to every other path of `files` from `source`
    // below the tree open at `sourceRoot` (the staged or the live tree).
    Status copyToRest(const QList<const PlannedFile *> &files, int sourceRoot, const QString &source);
    Status carryOver();
    // One entry of the live tree into the staged tree: a directory with its
    // mode and access lists, a file as a hard link, a link as a link. With
    // `replace` a different entry already staged there gives way to it.
    Status carryEntry(const TreeEntry &entry, bool replace);
    // Right before the switch: the live tree's own entries (managed() false)
    // win over what was carried earlier.
    Status reconcile();
    // Tavern's: installed (planned, in the old state, made as a part),
    // written (client.config, the markers), or its own state files.
    bool managed(const QString &path) const;
    bool provenStaged(const PlannedFile &file, const FileStat &there) const;
    Status makeParts();
    // S/cache for the Unity package: the one recovery proved this
    // install's, or a new one with its record.
    Status prepareCache();
    // Whether an S/cache without this install's record was removed as one
    // that holds nothing to lose (the rule is in the definition).
    Result<bool> takeOverUnrecordedCache(const QByteArray &id);
    // Whether S/next names the tree this transaction staged (m_nextId).
    bool nextIsStaged() const;
    Error notStaged() const;
    // The access of a directory made new in the side directory, for the
    // staged root of a first install.
    Status giveNewDirectoryAccess();
    Result<InstallState> finalState();
    Status commit();
    Status takeOverAppearedGame();
    Status cleanSide();
    bool upToDate(const InstallPlan &plan);
    bool installedStandInsAreBuilt() const;
    // `parent`: the staged directory holding `path`, `leaf` its name there.
    void journal(int parent, const QByteArray &leaf, const QString &path, const Md5 &md5);
    void journal(const QString &path, const Md5 &md5);
    void readJournal();
    // Tavern's own small files in the staged tree, made through its handle.
    Status placeTokenLink();
    Status writeClientConfig(game::Region region);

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
    // Every path Tavern writes in the tree and every directory above one.
    QSet<QString> m_written;
    // S/cache as recovery accepted it or as ensurePlayer left it: the
    // clean-up removes only that one.
    std::optional<TreeId> m_cacheId;
    QHash<QString, JournalEntry> m_journal;
    fs::Fd m_parent;
    fs::Fd m_side;
    // The staged tree, opened once when this transaction made it or proved
    // it its own: every write, link, rename and removal in it, and every
    // read of what was placed, goes through this handle and the handles
    // opened beneath it, never through its path, so a directory swapped in
    // under S/next meanwhile receives nothing.
    fs::Fd m_next;
    // The placed-files journal, opened once beneath m_next.
    fs::Fd m_journalFile;
    // The live tree, the one the record says this transaction replaces:
    // every link and copy of its files into the staged tree takes its
    // source beneath this handle.
    fs::Fd m_game;
    // The staged tree's identity, from the handle the transaction made or
    // proved it through; the switch publishes only it.
    std::optional<TreeId> m_nextId;
    bool m_liveExists = false;
    bool m_launchable = false;
    QList<StateFile> m_parts;
    QString m_unityVersion;
    QString m_errorKind;
    QString m_errorAction;
};

// Before anything is staged, so that a link or a special file in the live
// tree can never send a write elsewhere: every entry
// of the live tree is one the transaction can carry (a directory, a regular
// file, a link), on the game directory's own file system, and no link stands
// where Tavern writes (a planned file's directory, one of Tavern's parts):
// otherwise the run stops here, having changed nothing.
Status Run::checkLiveTree()
{
    m_liveEntries.clear();
    if (!m_liveExists)
        return {};
    // Through the handle on the live tree held since the start.
    auto entries = listTreeAt(m_game.get(), m_paths.game);
    if (!entries)
        return entries.error();
    QSet<QString> &written = m_written;
    written.clear();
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
        // The mount, not the device: a bind mount of the same file system
        // has its parent's st_dev. openBeneath refuses a mount point on
        // the way or as the entry itself (EXDEV).
        const fs::Fd opened(fs::openBeneath(m_game.get(), QFile::encodeName(entry.path), O_PATH));
        if (!opened.valid() && errno != EXDEV)
            return fs::ioError(QStringLiteral("cannot inspect %1").arg(where), errno);
        if (!opened.valid() || !fs::sameMount(m_game.get(), opened.get()))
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
    const auto [directory, leaf] = fs::splitLast(path);
    const auto parent = fs::openDirectoryBeneath(m_next.get(), directory, staged(directory));
    if (parent)
        journal(parent->get(), leaf, path, md5);
}

void Run::journal(int parent, const QByteArray &leaf, const QString &path, const Md5 &md5)
{
    struct stat status{};
    if (!fs::statAt(parent, leaf, status) || !S_ISREG(status.st_mode))
        return;
    const qint64 mtime = qint64(status.st_mtim.tv_sec) * 1'000'000'000 + qint64(status.st_mtim.tv_nsec);
    const QByteArray line = QByteArray::number(quint64(status.st_dev)) + ' ' + QByteArray::number(quint64(status.st_ino)) + ' '
                            + QByteArray::number(quint64(status.st_size)) + ' ' + QByteArray::number(mtime) + ' ' + toHex(md5).toLatin1() + ' '
                            + path.toUtf8() + '\n';
    if (!m_journalFile.valid())
        m_journalFile = fs::Fd(fs::openBeneath(m_next.get(), QByteArray(stateDirectoryName) + '/' + placedJournalName,
                                               O_WRONLY | O_CREAT | O_APPEND, 0644));
    if (m_journalFile.valid() && ::write(m_journalFile.get(), line.constData(), std::size_t(line.size())) == line.size()) {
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
    // Only whole lines: the last element is empty or a line a kill cut
    // short.
    QList<QByteArray> lines = bytes.split('\n');
    lines.removeLast();
    for (const QByteArray &line : std::as_const(lines)) {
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
    const auto [directory, leaf] = fs::splitLast(file.path);
    // Both ends through handles: the live file's directory beneath the live
    // tree's handle, the staged one beneath the staged tree's, so neither
    // name is resolved again between the check and the link.
    auto liveParent = fs::openDirectoryBeneath(m_game.get(), directory, live(directory));
    if (!liveParent)
        return liveParent.error();
    struct stat source{};
    if (!fs::statAt(liveParent->get(), leaf, source))
        return fs::ioError(QStringLiteral("cannot link %1 to %2").arg(live(file.path), staged(file.path)), errno);
    if (!S_ISREG(source.st_mode))
        return makeError(ErrorKind::Io, QStringLiteral("%1 is no longer a regular file; run the install again").arg(live(file.path)));
    struct stat target{};
    const bool there = fs::statAt(parent->get(), leaf, target);
    if (!(there && target.st_ino == source.st_ino && target.st_dev == source.st_dev)) {
        if (there)
            if (const Status removed = fs::removeAt(parent->get(), leaf, staged(file.path)); !removed)
                return removed;
        if ((source.st_mode & 07777) != 0644) {
            // A new inode with the planned mode: changing the mode of a hard
            // link would change the live file before the switch.
            const auto copied = copyFileAt(liveParent->get(), QFile::decodeName(leaf), parent->get(), leaf, 0644, live(file.path), staged(file.path));
            if (!copied)
                return copied.error();
        } else if (::linkat(liveParent->get(), leaf.constData(), parent->get(), leaf.constData(), 0) != 0) {
            return fs::ioError(QStringLiteral("cannot link %1 to %2").arg(live(file.path), staged(file.path)), errno);
        }
    }
    journal(parent->get(), leaf, file.path, file.contentKey);
    ++m_report.linkedFromLive;
    return {};
}

Status Run::copyToRest(const QList<const PlannedFile *> &files, int sourceRoot, const QString &source)
{
    const QString from = (sourceRoot == m_next.get() ? m_paths.next : m_paths.game) + u'/' + source;
    for (const PlannedFile *file : files) {
        if (sourceRoot == m_next.get() && file->path == source)
            continue;
        auto parent = stagedParent(file->path);
        if (!parent)
            return parent.error();
        const QByteArray leaf = fs::splitLast(file->path).second;
        const auto copied = copyFileAt(sourceRoot, source, parent->get(), leaf, 0644, from, staged(file->path));
        if (!copied)
            return copied.error();
        journal(parent->get(), leaf, file->path, file->contentKey);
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
    const QByteArray leaf = fs::splitLast(first.path).second;
    if (const Status moved = m_store->moveContent(key, parent->get(), leaf, 0644); !moved)
        return moved;
    journal(parent->get(), leaf, first.path, first.contentKey);
    if (const Status copied = copyToRest(files, m_next.get(), first.path); !copied)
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
    for (const TreeEntry &entry : std::as_const(m_liveEntries)) {
        const QString &path = entry.path;
        // Tavern's own state files; anything else under .tavern is carried.
        if (isTavernStateFile(path))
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
        if (const Status carried = carryEntry(entry, false); !carried)
            return carried;
    }
    return {};
}

Status Run::carryEntry(const TreeEntry &entry, bool replace)
{
    const QString &path = entry.path;
    const auto [directory, leafName] = fs::splitLast(path);
    if (entry.stat.directory) {
        if (replace) {
            // A file of an earlier carry where the live tree now has a
            // directory gives way, unless Tavern writes there.
            auto parent = fs::openDirectoryBeneath(m_next.get(), directory, staged(directory));
            struct stat there{};
            if (parent && fs::statAt(parent->get(), leafName, there) && !S_ISDIR(there.st_mode) && !m_written.contains(path))
                if (const Status removed = fs::removeAt(parent->get(), leafName, staged(path)); !removed)
                    return removed;
        }
        // The directory with its own mode, and its ACLs.
        auto made = fs::makeDirectoriesBeneath(m_next.get(), path, staged(path), mode_t(entry.stat.mode));
        if (!made) {
            if (made.error().kind == ErrorKind::Io)
                return {}; // a planned file now stands where it was
            return made.error();
        }
        const fs::Fd liveDirectory(fs::openBeneath(m_game.get(), QFile::encodeName(path), O_RDONLY | O_DIRECTORY));
        if (!liveDirectory.valid())
            return {}; // gone meanwhile; the reconciliation sees it
        return copyDirectoryAccess(liveDirectory.get(), made->get(), staged(path));
    }
    auto parent = fs::openDirectoryBeneath(m_next.get(), directory, staged(directory));
    if (!parent)
        return {}; // a planned file now stands where its directory was
    // The source beneath the live tree's handle.
    auto liveParent = fs::openDirectoryBeneath(m_game.get(), directory, live(directory));
    if (!liveParent) {
        if (replace)
            return {}; // gone meanwhile
        return liveParent.error();
    }
    struct stat there{};
    const bool exists = fs::statAt(parent->get(), leafName, there);
    QByteArray link;
    if (entry.stat.symlink) {
        link.resize(4096);
        const ssize_t length = ::readlinkat(liveParent->get(), leafName.constData(), link.data(), std::size_t(link.size()));
        if (length < 0 || length >= link.size())
            return ioError(QStringLiteral("cannot read the link %1").arg(live(path)));
        link.truncate(length);
    }
    if (exists) {
        if (!replace)
            return {}; // the planned tree or an earlier run of this one has it
        if (entry.stat.regular && S_ISREG(there.st_mode) && quint64(there.st_ino) == entry.stat.inode && quint64(there.st_dev) == entry.stat.device)
            return {}; // the same file
        if (entry.stat.symlink && S_ISLNK(there.st_mode)) {
            QByteArray current(4096, Qt::Uninitialized);
            const ssize_t length = ::readlinkat(parent->get(), leafName.constData(), current.data(), std::size_t(current.size()));
            if (length >= 0 && current.left(length) == link)
                return {};
        }
        if (S_ISDIR(there.st_mode)) {
            if (m_written.contains(path))
                return {}; // Tavern needs a directory there
            if (const Status removed = fs::removeAt(parent->get(), leafName, staged(path)); !removed)
                return removed;
        }
    }
    // Under a temporary name, then renamed over whatever is staged there.
    const QByteArray part = leafName + ".tavern-carry";
    ::unlinkat(parent->get(), part.constData(), 0);
    if (entry.stat.regular) {
        if (::linkat(liveParent->get(), leafName.constData(), parent->get(), part.constData(), 0) != 0) {
            if (errno == ENOENT && replace)
                return {}; // gone meanwhile
            return fs::ioError(QStringLiteral("cannot link %1 to %2").arg(live(path), staged(path)), errno);
        }
    } else if (::symlinkat(link.constData(), parent->get(), part.constData()) != 0) {
        return fs::ioError(QStringLiteral("cannot make the link %1").arg(staged(path)), errno);
    }
    if (::renameat(parent->get(), part.constData(), parent->get(), leafName.constData()) != 0) {
        const int error = errno;
        ::unlinkat(parent->get(), part.constData(), 0);
        return fs::ioError(QStringLiteral("cannot place %1").arg(staged(path)), error);
    }
    ++m_report.carried;
    return {};
}

// A staged file is proof of its content only while its journal line
// describes it as it is now.
bool Run::provenStaged(const PlannedFile &file, const FileStat &there) const
{
    const auto entry = m_journal.constFind(file.path);
    return there.regular && entry != m_journal.cend() && entry->md5 == file.contentKey && entry->id.inode == there.inode
           && entry->id.device == there.device && entry->size == there.size && entry->mtimeNs == there.mtimeNs;
}

bool Run::managed(const QString &path) const
{
    if (path == QLatin1String(stateDirectoryName) || isTavernStateFile(path) || path == QLatin1String(game::tokenLinkName)
        || path.startsWith(QLatin1String(".tavern-unity-staging-")))
        return true;
    if (m_planned.contains(path) || m_liveFiles.contains(path))
        return true;
    for (const StateFile &part : m_parts)
        if (part.path == path)
            return true;
    // client.config, the markers, the player's files: by their exact
    // paths. Nothing is Tavern's for lying under .tavern or among the
    // stand-ins: the state files, the stand-ins this run
    // made and those the old state lists are matched above; anything else
    // there is reconciled like any other file of mine.
    static const QStringList writes = tavernWrites();
    for (const QString &target : writes)
        if (target == path && !target.endsWith(QLatin1String("/x")))
            return true;
    return false;
}

Status Run::reconcile()
{
    if (!m_liveExists)
        return {};
    // Nothing of a directory that took the game directory's name meanwhile
    // is carried; commit() refuses to switch then.
    if (const auto liveId = treeIdAt(m_parent.get(), m_paths.gameName); !liveId || !m_record->replaces || !(*liveId == *m_record->replaces))
        return makeError(ErrorKind::Io, QStringLiteral("%1 is no longer the directory this install started from (it was moved or replaced "
                                                       "while the install ran); nothing of it was touched. Run the install again")
                                            .arg(m_paths.game));
    if (!nextIsStaged())
        return notStaged();
    // The live tree as it is now, checked again as before the staging.
    if (const Status checked = checkLiveTree(); !checked)
        return checked;
    const qint64 carriedBefore = m_report.carried;
    bool removedAny = false;
    QSet<QString> livePaths;
    for (const TreeEntry &entry : std::as_const(m_liveEntries)) {
        livePaths.insert(entry.path);
        if (managed(entry.path))
            continue;
        if (const Status carried = carryEntry(entry, true); !carried)
            return carried;
    }
    // What an earlier carry staged and the live tree no longer has, deepest
    // first; a directory Tavern writes into stays, and one that still holds
    // something Tavern's stays too (rmdir only removes an empty one).
    auto stagedEntries = listTreeAt(m_next.get(), m_paths.next);
    if (!stagedEntries)
        return stagedEntries.error();
    for (auto it = stagedEntries->rbegin(); it != stagedEntries->rend(); ++it) {
        const QString &path = it->path;
        if (livePaths.contains(path) || managed(path) || m_written.contains(path))
            continue;
        const auto [directory, leafName] = fs::splitLast(path);
        auto parent = fs::openDirectoryBeneath(m_next.get(), directory, staged(directory));
        if (!parent)
            continue;
        if (it->stat.directory) {
            if (::unlinkat(parent->get(), leafName.constData(), AT_REMOVEDIR) == 0)
                removedAny = true;
            else if (errno != ENOENT && errno != ENOTEMPTY && errno != EEXIST)
                return fs::ioError(QStringLiteral("cannot delete the directory %1").arg(staged(path)), errno);
        } else if (::unlinkat(parent->get(), leafName.constData(), 0) == 0) {
            removedAny = true;
        } else if (errno != ENOENT) {
            return fs::ioError(QStringLiteral("cannot delete %1").arg(staged(path)), errno);
        }
    }
    // The root's own mode and access lists: the staged
    // tree takes the game directory's place.
    auto root = fs::openDirectoryBeneath(m_parent.get(), QFile::decodeName(m_paths.gameName), m_paths.game);
    if (!root)
        return root.error();
    if (const Status copied = copyDirectoryAccess(root->get(), m_next.get(), m_paths.next); !copied)
        return copied;
    // The whole tree was flushed before; again only when this changed it.
    if (removedAny || m_report.carried != carriedBefore)
        return syncTreeAt(m_next.get(), m_paths.next);
    return fs::syncHandle(m_next.get(), m_paths.next);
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
    if (const Status linked = placeTokenLink(); !linked)
        return linked;
    // Where the parts go: real directories of the staged tree (a link
    // there was refused in checkLiveTree; these calls refuse one again).
    for (const QString &target : tavernWrites())
        if (auto made = stagedParent(target); !made)
            return made.error();

    if (const Status cache = prepareCache(); !cache)
        return cache;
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
    const unity::EnsureOutcome player = unity::ensurePlayerAt(m_next.get(), m_paths.next, m_paths.cache, unityOptions);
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
        return makeError(ErrorKind::NotFound, QStringLiteral("no built stand-ins were given to install"));
    // The one stand-in installer (src/launch/standins.h): the libraries, the
    // dllmap block, the player marker's entry for the config, the record
    // the launch check reads. It refuses a set that leaves an import of
    // this build uncovered, before it writes anything.
    const auto standIns = launch::installStandInsAt(m_settings.standInsDir, m_next.get(), m_paths.next);
    if (!standIns)
        return launchError(standIns.failure()).within(QStringLiteral("stand-ins"));
    QStringList libraries;
    for (const launch::StandInLibrary &library : standIns->installed.libraries)
        libraries.append(QLatin1String(launch::pluginsDir) + u'/' + library.file);
    m_report.standIns = libraries;
    m_report.standInDefaults.clear();
    for (const launch::DefaultAnswer &answer : standIns->installed.defaults)
        m_report.standInDefaults.append(answer.module + QLatin1String(": ") + answer.function);
    if (!m_report.standInDefaults.isEmpty())
        say(InstallPhase::Parts, QStringLiteral("%1 function(s) the game imports and the stand-ins lack get the default answer: %2")
                                     .arg(m_report.standInDefaults.size())
                                     .arg(m_report.standInDefaults.join(QLatin1String(", "))));
    bool icon = false;
    if (const Status written = writePlayerIconAt(m_next.get(), m_paths.next); written)
        icon = true;
    else if (written.error().kind != ErrorKind::NotFound)
        return written;
    const auto region = game::regionFromName(m_settings.region);
    if (!region)
        return makeError(ErrorKind::Unsupported, QStringLiteral("client.config: no game host for region '%1'").arg(m_settings.region));
    if (const Status config = writeClientConfig(*region); !config)
        return config;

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
        const FileStat stat = stagedStat(path);
        const auto md5 = md5OfFileAt(m_next.get(), path, staged(path));
        if (!stat.regular || !md5)
            return ioError(QStringLiteral("%1 is missing after it was made").arg(staged(path)));
        m_parts.append(StateFile{path, stat.size, *md5, stat.mtimeNs, stat.mode, origin});
        made.insert(path);
    }
    // A part of the old install that this one no longer makes goes.
    if (m_live)
        for (const StateFile &file : m_live->files)
            if (file.origin != FileOrigin::Blizzard && !made.contains(file.path) && !m_planned.contains(file.path))
                if (const Status removed = fs::removeBeneath(m_next.get(), file.path, staged(file.path)); !removed)
                    return removed;
    return point(u"parts");
}

// The login token's link (tokenplace.h: the text tokenLinkText gives) as
// <staged tree>/token, made beneath the staged tree's handle: a link that
// is there is replaced unless it already says the same, anything else is
// left as it is and stops the run.
Status Run::placeTokenLink()
{
    const QByteArray text = game::tokenLinkText(m_paths.game);
    const QString where = staged(QLatin1String(game::tokenLinkName));
    struct stat there{};
    if (fs::statAt(m_next.get(), game::tokenLinkName, there)) {
        if (!S_ISLNK(there.st_mode))
            return makeError(ErrorKind::Io, QStringLiteral("%1 is not the token link; it is left as it is").arg(where));
        QByteArray current(4096, Qt::Uninitialized);
        const ssize_t length = ::readlinkat(m_next.get(), game::tokenLinkName, current.data(), std::size_t(current.size()));
        if (length >= 0 && current.left(length) == text)
            return {};
    }
    // A new link under a temporary name, renamed over the old one.
    const QByteArray part = QByteArray(game::tokenLinkName) + ".tavern-part";
    ::unlinkat(m_next.get(), part.constData(), 0);
    if (::symlinkat(text.constData(), m_next.get(), part.constData()) != 0)
        return fs::ioError(QStringLiteral("cannot make the link %1").arg(where), errno);
    if (::renameat(m_next.get(), part.constData(), m_next.get(), game::tokenLinkName) != 0) {
        const int error = errno;
        ::unlinkat(m_next.get(), part.constData(), 0);
        return fs::ioError(QStringLiteral("cannot place the link %1").arg(where), error);
    }
    return {};
}

// client.config as src/game/clientconfig.h writes it (clientConfigText
// merges the lines of the one there), read and written beneath the staged
// tree's handle. The one there is usually a hard link to the live file:
// the new one is a new inode renamed over it, so the live file is not
// changed.
Status Run::writeClientConfig(game::Region region)
{
    const QString where = staged(QStringLiteral("client.config"));
    QByteArray existing;
    if (const fs::Fd fd(fs::openBeneath(m_next.get(), "client.config", O_RDONLY)); fd.valid()) {
        existing.resize(game::maxClientConfigSize + 1);
        qsizetype got = 0;
        while (got < existing.size()) {
            const ssize_t read = ::read(fd.get(), existing.data() + got, std::size_t(existing.size() - got));
            if (read < 0 && errno == EINTR)
                continue;
            if (read < 0)
                return fs::ioError(QStringLiteral("client.config: cannot read %1").arg(where), errno);
            if (read == 0)
                break;
            got += read;
        }
        if (got > game::maxClientConfigSize)
            return makeError(ErrorKind::TooLarge, QStringLiteral("client.config: %1 is larger than %2 bytes").arg(where).arg(game::maxClientConfigSize));
        existing.truncate(got);
    } else if (errno != ENOENT) {
        return fs::refusedPath(QStringLiteral("client.config: %1").arg(where), errno);
    }
    const auto text = game::clientConfigText(region, m_settings.locale, existing);
    if (!text)
        return makeError(ErrorKind::Io, QStringLiteral("client.config: ") + text.failure().message);
    return fs::writeAtomicallyAt(m_next.get(), "client.config", text.value(), 0644, where);
}

Status Run::prepareCache()
{
    const QByteArray id = m_record->installId.toUtf8() + '\n';
    // The one recovery proved this install's (its record names the
    // install, not the transaction: a later transaction of the same install,
    // another build, keeps the package), as it is.
    if (!(m_cacheId && treeIdAt(m_side.get(), "cache") == m_cacheId)) {
        m_cacheId.reset();
        struct stat there{};
        if (fs::statAt(m_side.get(), "cache", there)) {
            const auto taken = takeOverUnrecordedCache(id);
            if (!taken)
                return taken.error();
            if (!*taken)
                return makeError(ErrorKind::Unsupported, QStringLiteral("%1 is there, but it is not the Unity package cache of this install (it "
                                                                        "holds no record of it); nothing in it was changed. Move it out of %2 "
                                                                        "and run again")
                                                             .arg(m_paths.cache, m_paths.side));
        }
        // Made under a name bound to this transaction, with its record
        // written and flushed inside, and only then given its name: a kill at
        // any moment leaves either that name, which recovery deletes, or
        // S/cache with its record.
        const QByteArray building = QByteArray(incomingCachePrefix) + QFile::encodeName(m_record->transaction);
        const QString buildingPath = m_paths.side + u'/' + QFile::decodeName(building);
        if (const Status earlier = fs::removeAt(m_side.get(), building, buildingPath); !earlier)
            return earlier;
        if (::mkdirat(m_side.get(), building.constData(), 0700) != 0)
            return fs::ioError(QStringLiteral("cannot create %1").arg(buildingPath), errno);
        auto made = fs::openDirectoryBeneath(m_side.get(), QFile::decodeName(building), buildingPath);
        if (!made)
            return made.error();
        if (const Status written = writeSmallFileAt(made->get(), cacheRecordName, id, buildingPath + u'/' + QLatin1String(cacheRecordName),
                                                    [this] { return point(u"cache-record"); });
            !written)
            return written;
        if (::renameat2(m_side.get(), building.constData(), m_side.get(), "cache", RENAME_NOREPLACE) != 0)
            return fs::ioError(QStringLiteral("cannot make %1").arg(m_paths.cache), errno);
        if (const Status synced = fs::syncHandle(m_side.get(), m_paths.side); !synced)
            return synced;
        m_cacheId = idOf(made->get());
    }
    auto cache = fs::openDirectoryBeneath(m_side.get(), QStringLiteral("cache"), m_paths.cache);
    if (!cache)
        return cache.error();
    const auto there = idOf(cache->get());
    if (!there || !m_cacheId || !(*there == *m_cacheId))
        return makeError(ErrorKind::Io, QStringLiteral("%1 changed while the install prepared it").arg(m_paths.cache));
    return {};
}

Result<bool> Run::takeOverUnrecordedCache(const QByteArray &id)
{
    // S/cache without a record naming this install is taken over (deleted,
    // to be made again) only when it holds nothing anyone could lose:
    //   - nothing at all (an earlier Tavern's cache after its clean-up), or
    //   - nothing but install-id.tavern-part, a regular file whose bytes are
    //     a beginning of this install's record (none, some or all of
    //     "<install id>\n"): what an earlier Tavern, which wrote the record
    //     into S/cache itself, left when it was killed before the rename.
    // Any other entry, a link, a file of other bytes: false, and nothing
    // is touched. Only that one file is unlinked and the directory removed
    // with rmdir, which fails on anything that appeared meanwhile.
    const fs::Fd cache(fs::openBeneath(m_side.get(), "cache", O_RDONLY | O_DIRECTORY));
    if (!cache.valid())
        return false;
    const auto names = fs::namesIn(cache.get(), m_paths.cache);
    if (!names)
        return names.error();
    const QByteArray part = QByteArray(cacheRecordName) + ".tavern-part";
    if (*names == QList<QByteArray>{part}) {
        const fs::Fd file(fs::openBeneath(cache.get(), part, O_RDONLY | O_NOFOLLOW));
        struct stat opened{}, named{};
        if (!file.valid() || ::fstat(file.get(), &opened) != 0 || !S_ISREG(opened.st_mode) || opened.st_size > id.size())
            return false;
        QByteArray bytes(id.size() + 1, Qt::Uninitialized);
        const ssize_t got = ::pread(file.get(), bytes.data(), std::size_t(bytes.size()), 0);
        if (got < 0 || got != opened.st_size || !id.startsWith(QByteArrayView(bytes.constData(), got)))
            return false;
        if (!fs::statAt(cache.get(), part, named) || named.st_dev != opened.st_dev || named.st_ino != opened.st_ino)
            return false;
        if (::unlinkat(cache.get(), part.constData(), 0) != 0)
            return fs::ioError(QStringLiteral("cannot delete %1/%2").arg(m_paths.cache, QFile::decodeName(part)), errno);
    } else if (!names->isEmpty()) {
        return false;
    }
    if (::unlinkat(m_side.get(), "cache", AT_REMOVEDIR) != 0)
        return errno == ENOTEMPTY || errno == EEXIST ? Result<bool>(false)
                                                     : Result<bool>(fs::ioError(QStringLiteral("cannot delete %1").arg(m_paths.cache), errno));
    return true;
}

bool Run::nextIsStaged() const
{
    const auto id = treeIdAt(m_side.get(), "next");
    return id && m_nextId && *id == *m_nextId;
}

Error Run::notStaged() const
{
    return makeError(ErrorKind::Io, QStringLiteral("%1 is no longer the tree this install staged (it was moved or replaced while the install "
                                                   "ran); nothing was switched in and %2 was not touched. Run the install again")
                                        .arg(m_paths.next, m_paths.game));
}

Status Run::giveNewDirectoryAccess()
{
    // A directory made where the staged tree was made, with the mode a
    // first install always gave its root (0755 less the umask, or what a
    // default access list of the parent makes of it), lent to the staged
    // root and removed again. Its name is this transaction's, so an
    // interruption leaves nothing recovery does not recognise.
    const QByteArray probe = QByteArray(incomingPrefix) + QFile::encodeName(m_marker.transaction);
    const QString where = m_paths.side + u'/' + QFile::decodeName(probe);
    if (::mkdirat(m_side.get(), probe.constData(), 0755) != 0 && errno != EEXIST)
        return fs::ioError(QStringLiteral("cannot create %1").arg(where), errno);
    Status copied;
    {
        auto made = fs::openDirectoryBeneath(m_side.get(), QFile::decodeName(probe), where);
        if (!made)
            return made.error();
        copied = copyDirectoryAccess(made->get(), m_next.get(), m_paths.next);
    }
    if (::unlinkat(m_side.get(), probe.constData(), AT_REMOVEDIR) != 0)
        return fs::ioError(QStringLiteral("cannot delete %1").arg(where), errno);
    return copied;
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
    state.selectedFiles = m_files.size();
    state.unityVersion = m_unityVersion;
    for (const PlannedFile &file : std::as_const(m_files)) {
        const FileStat stat = stagedStat(file.path);
        if (!stat.regular || stat.size != file.size)
            return makeError(ErrorKind::Mismatch, QStringLiteral("the staged tree is incomplete: %1 is %2")
                                                      .arg(file.path, stat.regular ? QStringLiteral("%1 bytes, not %2").arg(stat.size).arg(file.size)
                                                                                   : QStringLiteral("missing")));
        // Every planned file was placed with proven bytes and journalled
        // as the inode it is now.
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
// login writes the token into it. What it holds is taken over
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
    // The tree this transaction replaces, by its identity: a directory that took the game directory's name meanwhile is
    // neither switched out nor deleted.
    const auto replaced = [this](const std::optional<TreeId> &id) { return id && m_record->replaces && *id == *m_record->replaces; };
    const auto notReplaced = [this]() {
        return makeError(ErrorKind::Io, QStringLiteral("%1 is no longer the directory this install started from (it was moved or replaced "
                                                       "while the install ran); nothing was switched in and nothing of it was touched. "
                                                       "Run the install again")
                                            .arg(m_paths.game));
    };
    // And the tree it publishes: S/next must be the tree
    // this transaction made or proved, by the identity of the handle held
    // since; after each rename the names are checked again and a rename
    // that moved something else is undone.
    const auto staged = [this](const std::optional<TreeId> &id) { return id && m_nextId && *id == *m_nextId; };
    if (!nextIsStaged())
        return notStaged();
    if (m_liveExists) {
        if (!replaced(treeIdAt(parent, name)))
            return notReplaced();
        Status exchanged = makeError(ErrorKind::Unsupported, QStringLiteral("exchange turned off"));
        if (!m_settings.withoutExchange) {
            if (::renameat2(parent, name.constData(), side, "next", RENAME_EXCHANGE) == 0)
                exchanged = Status{};
            else if (errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP)
                exchanged = makeError(ErrorKind::Unsupported, QStringLiteral("no RENAME_EXCHANGE here"));
            else
                return fs::ioError(QStringLiteral("cannot exchange %1 and %2").arg(m_paths.game, m_paths.next), errno);
            // Swapped between the check and the exchange: swapped back.
            if (exchanged && (!replaced(treeIdAt(side, "next")) || !staged(treeIdAt(parent, name)))) {
                const bool wasReplaced = replaced(treeIdAt(side, "next"));
                if (::renameat2(parent, name.constData(), side, "next", RENAME_EXCHANGE) != 0)
                    return fs::ioError(QStringLiteral("%1 changed during the switch and cannot be put back; the staged tree is in %2")
                                           .arg(m_paths.game, m_paths.next),
                                       errno);
                return wasReplaced ? notStaged() : notReplaced();
            }
        }
        if (!exchanged) {
            // Two renames; recover() rolls back an interruption between them.
            if (::renameat2(parent, name.constData(), side, "previous", RENAME_NOREPLACE) != 0)
                return fs::ioError(QStringLiteral("cannot rename %1 to %2").arg(m_paths.game, m_paths.previous), errno);
            if (!replaced(treeIdAt(side, "previous"))) {
                if (::renameat2(side, "previous", parent, name.constData(), RENAME_NOREPLACE) != 0)
                    return fs::ioError(QStringLiteral("%1 changed during the switch and is now %2; move it back by hand")
                                           .arg(m_paths.game, m_paths.previous),
                                       errno);
                return notReplaced();
            }
            if (const Status stop = point(u"between-renames"); !stop)
                return stop;
            // The previous install back where it was, when the staged tree
            // is not the one to publish.
            const auto putBack = [&]() -> Error {
                if (::renameat2(side, "previous", parent, name.constData(), RENAME_NOREPLACE) != 0)
                    return fs::ioError(QStringLiteral("%1 is not the tree this install staged, and the previous install cannot be put back "
                                                      "from %2; move it back by hand")
                                           .arg(m_paths.next, m_paths.previous),
                                       errno);
                return notStaged();
            };
            if (!nextIsStaged())
                return putBack();
            if (::renameat2(side, "next", parent, name.constData(), RENAME_NOREPLACE) != 0)
                return fs::ioError(QStringLiteral("cannot rename %1 to %2").arg(m_paths.next, m_paths.game), errno);
            if (!staged(treeIdAt(parent, name))) {
                if (::renameat2(parent, name.constData(), side, "next", RENAME_NOREPLACE) != 0)
                    return fs::ioError(QStringLiteral("%1 changed during the switch and cannot be put back; the previous install is in %2")
                                           .arg(m_paths.game, m_paths.previous),
                                       errno);
                return putBack();
            }
        }
    } else {
        int tries = 0;
        while (::renameat2(side, "next", parent, name.constData(), RENAME_NOREPLACE) != 0) {
            const int error = errno;
            if ((error != EEXIST && error != ENOTEMPTY) || ++tries > 3)
                return fs::ioError(QStringLiteral("cannot rename %1 to %2").arg(m_paths.next, m_paths.game), error);
            if (const Status taken = takeOverAppearedGame(); !taken)
                return taken;
            if (!nextIsStaged())
                return notStaged();
        }
        if (!staged(treeIdAt(parent, name))) {
            if (::renameat2(parent, name.constData(), side, "next", RENAME_NOREPLACE) != 0)
                return fs::ioError(QStringLiteral("%1 changed during the switch and cannot be put back").arg(m_paths.game), errno);
            return notStaged();
        }
    }
    if (const Status synced = fs::syncHandle(parent, m_paths.parent); !synced)
        return synced;
    if (const Status stop = point(u"exchanged"); !stop)
        return stop;
    // The marker of exactly the tree switched in: m_next is that tree now.
    const QString marker = stateDirectory(m_paths.game) + u'/' + QLatin1String(stagingMarkerName);
    const auto stateDir = fs::openDirectoryBeneath(m_next.get(), QLatin1String(stateDirectoryName), stateDirectory(m_paths.game));
    if (!stateDir)
        return stateDir.error();
    if (::unlinkat(stateDir->get(), stagingMarkerName, 0) != 0)
        return fs::ioError(QStringLiteral("cannot delete %1").arg(marker), errno);
    if (const Status synced = fs::syncHandle(stateDir->get(), stateDirectory(m_paths.game)); !synced)
        return synced;
    // Only the replaced tree is deleted; anything else under these names
    // stays where it is.
    for (const char *tree : {"next", "previous"}) {
        const auto id = treeIdAt(side, tree);
        struct stat there{};
        if (!id && !fs::statAt(side, tree, there))
            continue;
        if (!replaced(id)) {
            say(InstallPhase::Commit, QStringLiteral("%1/%2 is not the tree this install replaced; it is left as it is")
                                          .arg(m_paths.side, QLatin1String(tree)));
            continue;
        }
        if (const Status removed = discardAt(side, tree, m_record->transaction, m_paths.side); !removed)
            return removed;
    }
    return point(u"cleaned");
}

// The end of a successful run, still under the lock:
// only what is positively this transaction's goes. That is the staged tree
// with its marker or the tree it replaced, discard- and incoming- trees
// named after it, the Unity package's cache as recovery found it or
// ensurePlayer left it, and the record's own part file. Anything else (a
// name added after the recovery, a tree that took one of these names) is
// left where it is, with a line saying so.
Status Run::cleanSide()
{
    if (!m_side.valid())
        return {};
    const auto names = fs::namesIn(m_side.get(), m_paths.side);
    if (!names)
        return names.error();
    QList<QByteArray> left;
    for (const QByteArray &name : *names) {
        if (name == "lock" || name == sideRecordName)
            continue;
        const QString where = m_paths.side + u'/' + QFile::decodeName(name);
        const auto id = treeIdAt(m_side.get(), name);
        bool ours = false;
        if (name == QByteArray(sideRecordName) + ".tavern-part") {
            struct stat there{};
            ours = fs::statAt(m_side.get(), name, there) && S_ISREG(there.st_mode);
        } else if (m_record && (name == "next" || name == "previous")) {
            ours = id && m_record->replaces && *id == *m_record->replaces;
            if (!ours && id && name == "next") {
                const auto opened = fs::openDirectoryBeneath(m_side.get(), QStringLiteral("next"), m_paths.next);
                const auto marker = opened ? readStagingMarkerAt(opened->get()) : std::nullopt;
                ours = marker && marker->transaction == m_record->transaction && idOf(opened->get()) == id;
            }
        } else if (m_record && !transactionOfName(name).isEmpty()) {
            ours = transactionOfName(name) == m_record->transaction;
        } else if (name == "cache") {
            ours = id && m_cacheId && *id == *m_cacheId;
            // An empty one is no one's loss (rmdir removes only that).
            if (!ours && id && ::unlinkat(m_side.get(), "cache", AT_REMOVEDIR) == 0)
                continue;
        }
        if (!ours) {
            left.append(name);
            continue;
        }
        // A tree proven by what is inside it (the staged tree by its
        // marker, the cache by its record) is set aside under the
        // transaction's discard- name first: a deletion killed half way
        // may have taken that proof and left the rest.
        const bool provenTree = (name == "next" || name == "previous" || name == "cache") && m_record;
        if (const Status removed = provenTree ? discardAt(m_side.get(), name, m_record->transaction, m_paths.side)
                                              : fs::removeAt(m_side.get(), name, where);
            !removed)
            return removed;
    }
    if (!left.isEmpty())
        say(InstallPhase::Done, QStringLiteral("%1 holds %2, which this install did not make; it is left there. Move it out of %1 so the "
                                               "next install does not stop at it")
                                    .arg(m_paths.side, describe(left)));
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
    // of a sound install, the one tavern verify reports.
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
    // The tree this transaction replaces is the one read through m_game.
    const std::optional<TreeId> liveId = m_game.valid() ? idOf(m_game.get()) : std::nullopt;
    m_marker = StagingMarker{m_plan->version.buildConfig, m_settings.region, m_settings.locale, m_settings.only, randomId()};
    if (m_record && treeIdAt(m_side.get(), "next")) {
        // Proved through the handle that is kept.
        auto opened = fs::openDirectoryBeneath(m_side.get(), QStringLiteral("next"), m_paths.next);
        if (!opened)
            return opened.error();
        const auto earlier = readStagingMarkerAt(opened->get());
        const bool sameLive = m_record->replaces == liveId;
        if (earlier && sameLive && earlier->transaction == m_record->transaction && earlier->buildConfig == m_marker.buildConfig
            && earlier->region == m_marker.region && earlier->locale == m_marker.locale && earlier->only == m_marker.only
            && idOf(opened->get()) == treeIdAt(m_side.get(), "next")) {
            m_marker.transaction = earlier->transaction;
            m_nextId = idOf(opened->get());
            m_next = std::move(*opened);
            say(InstallPhase::Stage, QStringLiteral("resuming the interrupted install of this build"));
        } else if (const Status removed = discardAt(m_side.get(), "next", m_record->transaction, m_paths.side); !removed) {
            return removed;
        }
    }
    if (!m_next.valid()) {
        if (treeIdAt(m_side.get(), "next"))
            return makeError(ErrorKind::Unsupported, QStringLiteral("%1 is there, but it is not the staged tree of a recorded transaction; "
                                                                    "nothing was changed. Move it out of %2 and run again")
                                                         .arg(m_paths.next, m_paths.side));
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
        const QString incomingPath = m_paths.side + u'/' + QFile::decodeName(incoming);
        // Private from its first entry: the hard links
        // to the live files it will hold are reachable through it only by
        // me until the switch gives it the game directory's own access.
        if (::mkdirat(m_side.get(), incoming.constData(), 0700) != 0)
            return fs::ioError(QStringLiteral("cannot create %1").arg(incomingPath), errno);
        auto root = fs::openDirectoryBeneath(m_side.get(), QFile::decodeName(incoming), incomingPath);
        if (!root)
            return root.error();
        auto made = fs::makeDirectoriesBeneath(root->get(), QLatin1String(stateDirectoryName), incomingPath);
        if (!made)
            return made.error();
        if (const Status written = writeSmallFileAt(made->get(), stagingMarkerName, QJsonDocument(markerJson(m_marker)).toJson(), incomingPath);
            !written)
            return written;
        if (::renameat2(m_side.get(), incoming.constData(), m_side.get(), "next", RENAME_NOREPLACE) != 0)
            return fs::ioError(QStringLiteral("cannot make %1").arg(m_paths.next), errno);
        m_nextId = idOf(root->get());
        if (!m_nextId || !nextIsStaged())
            return notStaged();
        m_next = std::move(*root);
        if (const Status synced = fs::syncHandle(m_side.get(), m_paths.side); !synced)
            return synced;
    }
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
        // The directory the game directory goes into: the one place the
        // install itself makes (a first install into a new folder); the
        // lock makes nothing above the side directory.
        if (!statPath(m_paths.parent).exists)
            if (const Status made = makeDirectories(m_paths.parent); !made)
                return failed(made.error());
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
        // The cache is accepted only with its own record naming the
        // recorded install.
        if (m_record)
            m_cacheId = cacheOf(m_side.get(), m_record->installId);
        for (const QString &note : std::as_const(notes))
            say(InstallPhase::Resolve, note);
    }
    m_liveExists = statPath(m_paths.game).directory;
    m_report.firstInstall = !m_liveExists;
    // The live tree, opened once: what is linked or copied from it into the
    // staged tree is reached beneath this handle.
    if (m_liveExists && !m_settings.dryRun) {
        auto game = fs::openDirectoryBeneath(m_parent.get(), QFile::decodeName(m_paths.gameName), m_paths.game);
        if (!game)
            return failed(game.error());
        m_game = std::move(*game);
    }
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

    // A dry run reads the store and never writes it.
    auto store = m_settings.dryRun ? ObjectStore::openReadOnly(storeRoot) : ObjectStore::open(storeRoot);
    if (!store)
        return failed(store.error());
    m_store.emplace(std::move(*store));
    NetworkSourceOptions networkOptions = m_settings.network;
    networkOptions.region = m_settings.region;
    // The metadata requests stop with a cancel too.
    networkOptions.cancel = m_settings.cancel;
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
            const FileStat there = stagedStat(file.path);
            if (!there.exists)
                continue;
            const FileStat here = liveStat(file.path);
            if (here.exists && there.inode == here.inode && there.device == here.device)
                continue;
            if (there.regular && there.size == file.size && !provenStaged(file, there))
                toProve.append(&file);
        }
        QSet<QString> proven;
        if (!toProve.isEmpty()) {
            QStringList hashPaths;
            quint64 hashBytes = 0;
            for (const PlannedFile *file : std::as_const(toProve)) {
                hashPaths.append(file->path);
                hashBytes += file->size;
            }
            const auto hashes = hashFiles(m_settings, hashPaths, hashBytes, m_next.get());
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
            const FileStat there = stagedStat(file.path);
            const FileStat here = liveStat(file.path);
            const bool linkedToLive = there.exists && here.exists && there.inode == here.inode && there.device == here.device;
            // A staged file that is the live one is proven by the live
            // checks below or not at all: its journal line from an earlier
            // run says nothing once the shared bytes changed; stageFromLive writes a new one when it holds.
            if (linkedToLive)
                m_journal.remove(file.path);
            if (there.exists && !linkedToLive) {
                if (there.regular && there.size == file.size && (provenStaged(file, there) || proven.contains(file.path))) {
                    ++m_report.keptFromStaging;
                    continue;
                }
                if (const Status removed = fs::removeBeneath(m_next.get(), file.path, staged(file.path)); !removed)
                    return failed(removed.error());
                m_journal.remove(file.path);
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
            quint64 hashBytes = 0;
            for (const PlannedFile *file : std::as_const(toHash)) {
                hashPaths.append(file->path);
                hashBytes += file->size;
            }
            const auto hashes = hashFiles(m_settings, hashPaths, hashBytes, m_game.get());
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
                const FileStat stat = liveStat(file.path);
                const bool hashed = m_known && m_known->contains(file.path) && knownMatch(stat, m_known->value(file.path));
                if (hashed ? m_known->value(file.path).md5 == file.md5 : fastMatch(stat, file))
                    liveByContent.insert(toHex(file.md5), file.path);
            }
        // Only a staged file proven now is a source: its journal line
        // describes it as it is.
        QHash<QString, QString> stagedByContent;
        for (const PlannedFile &file : std::as_const(m_files))
            if (provenStaged(file, stagedStat(file.path)))
                stagedByContent.insert(toHex(file.contentKey), file.path);
        for (auto it = m_need.begin(); it != m_need.end();) {
            // Paths below the staged tree first, else below the live one.
            QString source = stagedByContent.value(it.key());
            int sourceRoot = m_next.get();
            if (source.isEmpty() || !stagedStat(source).regular) {
                source = liveByContent.value(it.key());
                sourceRoot = m_game.get();
            }
            if (source.isEmpty()) {
                ++it;
                continue;
            }
            if (const Status copied = copyToRest(*it, sourceRoot, source); !copied)
                return failed(copied.error());
            it = m_need.erase(it);
        }
        // Objects of an earlier run in the store, each proven again by its
        // bytes first: one that no longer matches its name goes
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
            if (!locator->looseNote().isEmpty())
                say(InstallPhase::Fetch, locator->looseNote());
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
        m_journalFile.reset();
        if (const auto stateDir = fs::openDirectoryBeneath(m_next.get(), QLatin1String(stateDirectoryName), staged(QLatin1String(stateDirectoryName))))
            ::unlinkat(stateDir->get(), placedJournalName, 0);
        if (const Status written = writeInstallStateAt(m_next.get(), m_paths.next, *state); !written)
            return failed(written.error());
        if (const Status synced = syncTreeAt(m_next.get(), m_paths.next); !synced)
            return failed(synced.error());
        if (::syncfs(m_next.get()) != 0)
            return failed(fs::ioError(QStringLiteral("cannot flush the file system of %1").arg(m_paths.next), errno));
        if (const Status stop = point(u"state-written"); !stop)
            return failed(stop.error());
        // The live tree's own files as they are now win over what was
        // carried, as close to the switch as can be.
        if (m_liveExists) {
            if (const Status reconciled = reconcile(); !reconciled)
                return failed(reconciled.error().within(QStringLiteral("nothing was switched in")));
        } else if (const Status access = giveNewDirectoryAccess(); !access) {
            return failed(access.error());
        }
        if (const Status committed = commit(); !committed)
            return failed(committed.error());
        m_next.reset();
        m_game.reset();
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
    case InstallPhase::Check: return QStringLiteral("check");
    case InstallPhase::Hash: return QStringLiteral("hash");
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
            outcome.error = makeError(ErrorKind::Ambiguous, taken.failure().message);
            outcome.action = taken.failure().action + QLatin1String(" ('tavern verify --no-repair' checks without changing anything.)");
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
    // A state that breaks only the rules on its rows still records the
    // selection and the build the directory holds: the
    // check and a repair go by them, not by the settings of this call.
    std::optional<InstallState> recorded;
    if (!state) {
        if (const auto lenient = readInstallState(paths->game, false); lenient && lenient->has_value()) {
            recorded = **lenient;
        } else {
            say(QStringLiteral("the install state cannot be read (%1); checking against the current build").arg(state.error().message));
            // A broken state is damage, not an install with nothing to check;
            // a repair writes a whole one again.
            report.installProblems.append(InstallProblem{QStringLiteral("state"), state.error().message});
        }
    }
    std::optional<InstallState> live = state ? *state : std::optional<InstallState>();

    // What to check: the state's files, or (no state) the planned files of
    // the build the patch service names, or (a recorded state without its
    // rows) of the build it records.
    QList<StateFile> files;
    InstallSettings repair = settings.install;
    repair.lockHeld = true;
    const auto pinnedOf = [](const InstallState &from) {
        VersionRecord version;
        version.region = from.region;
        version.buildConfig = from.buildConfig;
        version.cdnConfig = from.cdnConfig;
        version.buildId = from.buildId;
        version.versionsName = from.version;
        return version;
    };
    if (!live) {
        const QString storeRoot = settings.install.storeRoot.isEmpty() ? defaultStoreRoot() : settings.install.storeRoot;
        if (const Status apart = checkStoreApart(*paths, storeRoot); !apart)
            return verifyFailed(apart.error(), cancel);
        // Without repair nothing is written, the store included.
        auto store = settings.repair ? ObjectStore::open(storeRoot) : ObjectStore::openReadOnly(storeRoot);
        if (!store)
            return verifyFailed(store.error(), cancel);
        NetworkSourceOptions networkOptions = settings.install.network;
        networkOptions.region = recorded ? recorded->region : settings.install.region;
        networkOptions.cancel = cancel;
        NetworkSource source(networkOptions, &*store);
        const PlanRequest request = recorded ? PlanRequest{recorded->region, recorded->locale}
                                             : PlanRequest{settings.install.region, settings.install.locale};
        auto plan = recorded                  ? planBuild(source, request, pinnedOf(*recorded))
                    : settings.install.pinned ? planBuild(source, request, *settings.install.pinned)
                                              : planInstall(source, request);
        if (!plan)
            return verifyFailed(plan.error(), cancel);
        const QStringList only = recorded ? recorded->only : settings.install.only;
        QList<StateFile> planned;
        for (const PlannedFile &file : std::as_const(plan->files))
            if (matchesOnly(file.path, only))
                planned.append(StateFile{file.path, file.size, file.contentKey, -1, 0644, FileOrigin::Blizzard});
        if (recorded) {
            const bool rows = std::any_of(recorded->files.cbegin(), recorded->files.cend(),
                                          [](const StateFile &file) { return file.origin == FileOrigin::Blizzard; });
            if (recorded->selectedFiles < 0 && !rows && planned.isEmpty() && recorded->unityVersion.isEmpty()) {
                // Written before "selectedFiles": a selection that matches
                // nothing of its build, a sound install.
                live = recorded;
            } else {
                report.installProblems.append(InstallProblem{QStringLiteral("state"), state.error().message});
                say(QStringLiteral("the install state lost rows (%1); checking against the build it records, %2")
                        .arg(state.error().message, recorded->version));
                report.version = recorded->version;
                repair.region = recorded->region;
                repair.locale = recorded->locale;
                repair.only = recorded->only;
                repair.pinned = plan->version;
                files = planned;
                for (const StateFile &file : std::as_const(recorded->files))
                    if (file.origin != FileOrigin::Blizzard)
                        files.append(file);
            }
        } else {
            report.adopted = true;
            report.version = plan->version.versionsName;
            repair.pinned = plan->version;
            files = planned;
        }
    }
    if (live) {
        report.version = live->version;
        files = live->files;
        repair.region = live->region;
        repair.locale = live->locale;
        repair.only = live->only;
        repair.pinned = pinnedOf(*live);
    }

    // --- the check ---------------------------------------------------------------
    QElapsedTimer checkClock;
    checkClock.start();
    KnownFiles known;
    QList<qsizetype> toHash;
    QList<FileStat> stats;
    stats.reserve(files.size());
    CheckProgress checking(settings.install, files.size());
    for (qsizetype i = 0; i < files.size(); ++i) {
        if (!checking.advance(i))
            return verifyFailed(makeError(ErrorKind::Io, QStringLiteral("cancelled")), cancel);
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
    checking.finish();
    QStringList hashPaths;
    for (const qsizetype i : std::as_const(toHash)) {
        hashPaths.append(paths->game + u'/' + files.at(i).path);
        report.hashedBytes += files.at(i).size;
    }
    if (!toHash.isEmpty())
        say(QStringLiteral("hashing %1 files, %2 bytes").arg(toHash.size()).arg(report.hashedBytes));
    const auto hashes = hashFiles(settings.install, hashPaths, report.hashedBytes);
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
    // launch and the installer's up-to-date decision.
    if (live && !live->unityVersion.isEmpty() && !isCancelled(cancel)) {
        // Without repair nothing is written and no lock taken: a missing token link is reported, not put back.
        const launch::PreflightReport preflight = launch::checkLaunchable(
            paths->game, launch::LaunchPurpose::SelfTest, settings.repair ? launch::PreflightMode::Repair : launch::PreflightMode::Inspect);
        for (const launch::LaunchFailure &failure : preflight.problems)
            report.installProblems.append(InstallProblem{QStringLiteral("launch:") + launch::nameOf(failure.kind), failure.message});
        if (preflight.tokenLinkMissing)
            report.installProblems.append(InstallProblem{QStringLiteral("token-link"),
                                                         QStringLiteral("%1/token, the link to the saved login, is missing; a repair or the "
                                                                        "launch puts it back")
                                                             .arg(paths->game)});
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
                outcome.action = repaired.action;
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
