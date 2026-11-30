// SPDX-License-Identifier: GPL-3.0-or-later
#include "foldermove.h"

#include "canceltoken.h"
#include "installlock.h"
#include "treecopy.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>

#include <cerrno>
#include <cstring>
#include <memory>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::locations {

namespace {

using tree::Identity;

constexpr char lockFileName[] = "lock";

QByteArray native(const QString &path)
{
    return QFile::encodeName(path);
}

QString systemText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

QString gameDirectoryOf(const QString &folder)
{
    return folder + QLatin1Char('/') + QLatin1String(gameDirectoryName);
}

QString sideName()
{
    return QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern");
}

QString parentPath(const QString &path)
{
    return QFileInfo(path).absolutePath();
}

QString lastName(const QString &path)
{
    return QFileInfo(path).fileName();
}

void hit(const std::function<void(QStringView)> &checkpoint, QStringView point)
{
    if (checkpoint)
        checkpoint(point);
}

Identity identityAt(const QString &path)
{
    struct stat status{};
    if (::lstat(native(path).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return {};
    return Identity{quint64(status.st_dev), quint64(status.st_ino)};
}

Identity identityIn(int parent, const QString &name)
{
    struct stat status{};
    if (!fs::statAt(parent, native(name), status) || !S_ISDIR(status.st_mode))
        return {};
    return Identity{quint64(status.st_dev), quint64(status.st_ino)};
}

// The directory holding `path`, opened as the user named it (links above
// the last component are the user's choice).
fs::Fd openParent(const QString &path)
{
    return fs::Fd(::open(native(parentPath(path)).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
}

// The game directory's lock of a folder. The lock makes nothing above its
// side directory (src/launch/installlock.h), so a folder that is gone is
// not brought back by locking it; that case is "io", told apart from a lock
// someone holds.
struct HeldLock {
    std::unique_ptr<launch::InstallLock> lock;
    QString kind;
    QString error;
};

HeldLock lockFolder(const QString &folder, const QString &command)
{
    HeldLock held;
    auto taken = launch::InstallLock::acquire(gameDirectoryOf(folder), launch::LockPurpose::Install, command);
    if (!taken) {
        const bool gone = !identityAt(folder).valid();
        held.kind = gone ? QStringLiteral("io") : launch::nameOf(taken.failure().kind);
        held.error = gone ? QStringLiteral("%1 is not there").arg(folder) : taken.failure().message;
        return held;
    }
    held.lock = std::make_unique<launch::InstallLock>(std::move(taken).value());
    return held;
}

// Takes and releases the lock of a folder whose lock file came with it
// (a rename moves the held lock's file along): the release removes the file
// and the side directory, if nothing else is in it.
void tidyMovedLock(const QString &folder)
{
    const QString side = folder + QLatin1Char('/') + sideName();
    if (!QFileInfo::exists(side + QLatin1Char('/') + QLatin1String(lockFileName)))
        return;
    auto taken = launch::InstallLock::acquire(gameDirectoryOf(folder), launch::LockPurpose::Install, QStringLiteral("tavern folder"));
    if (taken)
        taken.value().release();
}

// The exclusive flock(2) on the folder itself, the lock a login and a
// logout take to write or remove the saved login (src/game/tokenplace.h),
// on the open directory the move works on. Waiting is fine (a login holds
// it for a moment); any other failure is a refusal (third review T13).
class LoginLock {
public:
    QString take(int fd)
    {
        while (::flock(fd, LOCK_EX) != 0) {
            if (errno == EINTR)
                continue;
            return QStringLiteral("cannot lock the folder for the saved login: %1").arg(systemText(errno));
        }
        m_fd = fd;
        return {};
    }
    void release()
    {
        if (m_fd >= 0)
            ::flock(m_fd, LOCK_UN);
        m_fd = -1;
    }
    ~LoginLock() { release(); }

private:
    int m_fd = -1;
};

// The marker of an open folder, read without following a link.
struct MarkerFacts {
    bool present = false;
    QString id;
    QString move;
};

MarkerFacts markerOf(int folder)
{
    MarkerFacts facts;
    const fs::Fd fd(::openat(folder, markerName, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat status{};
    if (!fd.valid() || ::fstat(fd.get(), &status) != 0 || !S_ISREG(status.st_mode))
        return facts;
    QByteArray bytes(4096, Qt::Uninitialized);
    const ssize_t got = ::read(fd.get(), bytes.data(), std::size_t(bytes.size()));
    if (got < 0)
        return facts;
    bytes.truncate(qsizetype(got));
    const QJsonObject object = QJsonDocument::fromJson(bytes).object();
    facts.present = true;
    facts.id = object.value(QStringLiteral("id")).toString();
    facts.move = object.value(QStringLiteral("move")).toString();
    return facts;
}

// Whether the open folder shows it is Tavern's (places.h lookInto, but
// through the handle the move works on), and what in it is not.
struct Evidence {
    bool tavern = false;
    MarkerFacts marker;
    QStringList foreign;
};

Evidence evidenceOf(int folder)
{
    Evidence evidence;
    evidence.marker = markerOf(folder);
    const auto isA = [folder](const char *relative, mode_t type) {
        struct stat status{};
        const int fd = fs::openBeneath(folder, QByteArray(relative), O_PATH);
        if (fd < 0)
            return false;
        const bool is = ::fstat(fd, &status) == 0 && (status.st_mode & S_IFMT) == type;
        ::close(fd);
        return is;
    };
    evidence.tavern = evidence.marker.present || isA("hearthstone/.tavern/install.json", S_IFREG) || isA("store/tavern-store.json", S_IFREG)
                   || isA(".hearthstone.tavern-token", S_IFREG);
    if (const auto names = fs::namesIn(folder, QString()))
        for (const QByteArray &name : *names)
            if (!isOwnName(QFile::decodeName(name)))
                evidence.foreign.append(QFile::decodeName(name));
    evidence.foreign.sort();
    return evidence;
}

// Whether the settings file lies inside the open folder, by identity: the
// nearest existing directory of its path, walked up (third review T14).
bool settingsInside(const QString &settingsPath, int folder, const QString &folderPath)
{
    if (isSameOrBelow(settingsPath, folderPath))
        return true;
    QString directory = parentPath(settingsPath);
    while (directory != QLatin1String("/") && !QFileInfo::exists(directory))
        directory = parentPath(directory);
    const fs::Fd fd(::open(native(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    return fd.valid() && tree::isWithin(fd.get(), tree::identityOf(folder));
}

// The mount id of an open directory, or its device when the kernel gives
// none (dirhandle.h mountIdOf).
quint64 mountOf(int fd)
{
    quint64 id = 0;
    if (fs::mountIdOf(fd, id))
        return id;
    struct stat status{};
    return ::fstat(fd, &status) == 0 ? quint64(status.st_dev) : 0;
}

// ---- the manifest file -------------------------------------------------------------

// Beside the settings file, which does not move with the folder (T14): the
// list of what a copy holds, until the move ends.
QString manifestPathFor(const QString &settingsPath, const QString &id)
{
    const QFileInfo info(settingsPath);
    return info.absolutePath() + QLatin1Char('/') + info.fileName() + QStringLiteral(".move-") + id + QStringLiteral(".json");
}

QString sha256Of(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

std::optional<tree::Manifest> readManifest(const QString &path, const QString &hash)
{
    QFile file(path);
    if (hash.isEmpty() || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QByteArray bytes = file.read(256 * 1024 * 1024);
    if (sha256Of(bytes) != hash)
        return std::nullopt;
    return tree::Manifest::fromJson(bytes);
}

// ---- journal writes ---------------------------------------------------------------------

QString writeRecord(const QString &settingsPath, const MoveRecord &record)
{
    return editSettingsLocked(settingsPath, [&record](QJsonObject &object) { object.insert(QStringLiteral("folderMove"), record.toJson()); });
}

// Drops the journal (and the manifest file first: a journal without its
// manifest is still understood).
QString finishJournal(const QString &settingsPath, const MoveRecord &record, bool locked, const QString &folder = {})
{
    QFile::remove(manifestPathFor(settingsPath, record.id));
    const auto edit = [&folder](QJsonObject &object) {
        object.remove(QStringLiteral("folderMove"));
        if (!folder.isEmpty())
            object.insert(QStringLiteral("tavernFolder"), folder);
    };
    return locked ? editSettingsFile(settingsPath, edit) : editSettingsLocked(settingsPath, edit);
}

void setFolderKeys(QJsonObject &object, const QString &folder, const QString &folderId)
{
    object.insert(QStringLiteral("tavernFolder"), folder);
    if (!folderId.isEmpty())
        object.insert(QStringLiteral("tavernFolderId"), folderId);
    else
        object.remove(QStringLiteral("tavernFolderId"));
    QJsonObject paths = object.value(QStringLiteral("locations")).toObject();
    for (const char *key : {"gameDirectory", "gameHome", "store"})
        paths.remove(QLatin1String(key));
    if (paths.isEmpty())
        object.remove(QStringLiteral("locations"));
    else
        object.insert(QStringLiteral("locations"), paths);
}

// Removes the old folder's root once it is empty: through its parent, only
// while the name is still that directory.
void removeEmptyRoot(const QString &folder, const Identity &identity)
{
    const fs::Fd parent = openParent(folder);
    if (parent.valid() && identityIn(parent.get(), lastName(folder)) == identity)
        ::unlinkat(parent.get(), native(lastName(folder)).constData(), AT_REMOVEDIR);
}

// What is left of the old folder after its manifest entries went: the
// side directory goes with the lock's release (its own entries were in the
// manifest), the root when nothing else is in it.
void tidyOldFolder(int folder, const QString &path, const Identity &identity, HeldLock &held)
{
    held.lock.reset();
    ::unlinkat(folder, native(sideName()).constData(), AT_REMOVEDIR);
    if (const auto names = fs::namesIn(folder, path); names && names->isEmpty())
        removeEmptyRoot(path, identity);
}

// ---- bringing an earlier store in ------------------------------------------------------

// resolver.h step 4, kept installs: the old store (a directory holding its
// own marker, read without following a link) comes into the folder: one
// rename on one file system, else a copy into a staging directory this
// function made (0700, a name of its own), renamed to "store" once checked,
// and then the old store's entries that were copied and checked go. A
// "store" the folder has already, and whatever was under other names, stay
// (third review T5). The old store's own lock is held throughout, so no
// Tavern writes into it meanwhile. Runs with the settings lock held.
struct Brought {
    QString problem;
    // Not finished: the record stays for the next start.
    bool again = false;
};

Brought bringStore(const QString &settingsPath, const Saved &saved, const std::function<void(QStringView)> &checkpoint)
{
    Brought brought;
    const QString from = saved.storeFrom;
    const QString folder = saved.folder;
    const QString storeShown = folder + QLatin1Char('/') + QLatin1String(storeName);
    int error = 0;
    const fs::Fd folderFd = tree::openFolder(folder, &error);
    if (!folderFd.valid()) {
        brought.problem = QStringLiteral("cannot open %1: %2").arg(folder, systemText(error));
        brought.again = error == ENOENT;
        return brought;
    }
    std::optional<StoreRecord> record = saved.storeMove;
    const Identity stagingId = record ? Identity{record->stagingDevice, record->stagingInode} : Identity{};
    const Identity storeId = identityIn(folderFd.get(), QLatin1String(storeName));
    std::optional<tree::Manifest> manifest;
    bool placed = false;
    if (record && stagingId.valid() && storeId == stagingId) {
        manifest = readManifest(manifestPathFor(settingsPath, record->id), record->manifest);
        placed = manifest.has_value();
    }
    if (record && !placed) {
        // A copy that was not placed: its staging directory goes (only that
        // one), and the store is brought in from the start.
        if (stagingId.valid())
            static_cast<void>(tree::removeOwnedDirectory(folderFd.get(), record->staging, stagingId, folder + u'/' + record->staging));
        else
            ::unlinkat(folderFd.get(), native(record->staging).constData(), AT_REMOVEDIR);
        QFile::remove(manifestPathFor(settingsPath, record->id));
        record.reset();
    }
    const fs::Fd oldFd = tree::openFolder(from, &error);
    if (!oldFd.valid()) {
        // Gone already (a rename that a kill interrupted right after).
        if (error != ENOENT)
            brought.problem = QStringLiteral("the earlier store %1 cannot be opened (%2); it stays where it is").arg(from, systemText(error));
        return brought;
    }
    if (!placed && storeId.valid()) {
        brought.problem = QStringLiteral("the folder has a store of its own (%1); the earlier store stays in %2, which only saves fetching "
                                         "again and may be removed by hand")
                              .arg(storeShown, from);
        return brought;
    }
    // A store by its own marker (a placed copy has proven it already, and
    // the removal may have taken the marker before a kill).
    if (!placed) {
        const fs::Fd marker(::openat(oldFd.get(), "tavern-store.json", O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        struct stat status{};
        if (!marker.valid() || ::fstat(marker.get(), &status) != 0 || !S_ISREG(status.st_mode))
            return brought;
    }
    // The store's own lock (src/engine/objectstore.h: the one process using
    // the store holds it).
    fs::Fd lock(::openat(oldFd.get(), lockFileName, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
    const bool madeLock = lock.valid();
    if (!madeLock)
        lock = fs::Fd(::openat(oldFd.get(), lockFileName, O_RDWR | O_NOFOLLOW | O_CLOEXEC));
    if (!lock.valid() || ::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) {
        brought.problem = QStringLiteral("the earlier store %1 is in use by another Tavern; it is brought in at the next start").arg(from);
        brought.again = true;
        return brought;
    }
    const Identity oldId = tree::identityOf(oldFd.get());
    tree::Control control;
    control.checkpoint = checkpoint;
    if (!placed) {
        const fs::Fd oldParent = openParent(from);
        if (oldParent.valid() && identityIn(oldParent.get(), lastName(from)) == oldId && mountOf(oldParent.get()) == mountOf(folderFd.get())
            && fs::sameMount(oldParent.get(), oldFd.get())) {
            if (::renameat2(oldParent.get(), native(lastName(from)).constData(), folderFd.get(), storeName, RENAME_NOREPLACE) == 0) {
                // The lock file this run made to hold the store came along;
                // it goes again (the store makes its own when opened).
                struct stat now{}, held{};
                const fs::Fd moved = tree::openChild(folderFd.get(), QLatin1String(storeName));
                if (madeLock && moved.valid() && fs::statAt(moved.get(), lockFileName, now) && ::fstat(lock.get(), &held) == 0
                    && now.st_ino == held.st_ino)
                    ::unlinkat(moved.get(), lockFileName, 0);
                hit(checkpoint, u"store-moved");
                return brought;
            }
            if (errno != EXDEV) {
                brought.problem = QStringLiteral("cannot move %1 to %2: %3").arg(from, storeShown, systemText(errno));
                return brought;
            }
        }
        // Across file systems: a staging directory of this run's own.
        StoreRecord made;
        made.id = newId();
        made.staging = QStringLiteral(".") + QLatin1String(storeName) + QStringLiteral(".tavern-incoming-") + made.id;
        const auto journal = [&settingsPath, &made] {
            return editSettingsFile(settingsPath, [&made](QJsonObject &object) { object.insert(QStringLiteral("storeMove"), made.toJson()); });
        };
        if (const QString written = journal(); !written.isEmpty()) {
            brought.problem = written;
            return brought;
        }
        if (::mkdirat(folderFd.get(), native(made.staging).constData(), 0700) != 0) {
            brought.problem = QStringLiteral("cannot create %1/%2: %3").arg(folder, made.staging, systemText(errno));
            return brought;
        }
        const fs::Fd staging = tree::openChild(folderFd.get(), made.staging);
        const Identity madeId = tree::identityOf(staging.get());
        made.stagingDevice = madeId.device;
        made.stagingInode = madeId.inode;
        if (const QString written = journal(); !written.isEmpty() || !staging.valid()) {
            static_cast<void>(tree::removeOwnedDirectory(folderFd.get(), made.staging, madeId, folder + u'/' + made.staging));
            brought.problem = written.isEmpty() ? QStringLiteral("cannot open %1/%2").arg(folder, made.staging) : written;
            return brought;
        }
        hit(checkpoint, u"store-staged");
        tree::Manifest copied;
        copied.id = made.id;
        tree::ScanOptions options;
        options.skip = {QLatin1String(lockFileName)};
        const QString stagingShown = folder + u'/' + made.staging;
        tree::Outcome outcome = tree::scanTree(oldFd.get(), from, options, copied);
        control.point = QStringLiteral("store-copying");
        if (outcome.ok())
            outcome = tree::copyTree(oldFd.get(), from, staging.get(), stagingShown, copied, control);
        control.point.clear();
        if (outcome.ok())
            outcome = tree::verifyCopy(oldFd.get(), from, staging.get(), stagingShown, copied, control);
        if (outcome.ok()) {
            const QByteArray bytes = copied.toJson();
            const SettingsWrite written = writeFileChecked(manifestPathFor(settingsPath, made.id), bytes, 0600);
            made.manifest = sha256Of(bytes);
            if (written.state == SettingsWrite::State::Failed)
                outcome = tree::Outcome{written.error, QStringLiteral("io")};
            else if (const QString recorded = journal(); !recorded.isEmpty())
                outcome = tree::Outcome{recorded, QStringLiteral("io")};
        }
        if (outcome.ok() && ::renameat2(folderFd.get(), native(made.staging).constData(), folderFd.get(), storeName, RENAME_NOREPLACE) != 0)
            outcome = tree::Outcome{QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, storeShown, systemText(errno)), QStringLiteral("io")};
        if (!outcome.ok()) {
            static_cast<void>(tree::removeOwnedDirectory(folderFd.get(), made.staging, madeId, stagingShown));
            QFile::remove(manifestPathFor(settingsPath, made.id));
            static_cast<void>(editSettingsFile(settingsPath, [](QJsonObject &object) { object.remove(QStringLiteral("storeMove")); }));
            brought.problem = QStringLiteral("the earlier store stays in %1: %2").arg(from, outcome.error);
            return brought;
        }
        static_cast<void>(::fsync(folderFd.get()));
        hit(checkpoint, u"store-moved");
        record = made;
        manifest = std::move(copied);
    }
    // The old store's entries that were copied and checked, and nothing
    // else; its lock file last (this run holds it).
    control.point = QStringLiteral("store-removing");
    const tree::Removed removed = tree::removeVerified(oldFd.get(), from, *manifest, control);
    struct stat lockNow{}, lockHeld{};
    if (fs::statAt(oldFd.get(), lockFileName, lockNow) && ::fstat(lock.get(), &lockHeld) == 0 && lockNow.st_ino == lockHeld.st_ino)
        ::unlinkat(oldFd.get(), lockFileName, 0);
    tree::Removed left = removed;
    left.added.removeAll(QLatin1String(lockFileName));
    if (const auto names = fs::namesIn(oldFd.get(), from); names && names->isEmpty()) {
        removeEmptyRoot(from, oldId);
        // The old cache directory, if the store was all it held.
        ::rmdir(native(parentPath(from)).constData());
    }
    brought.problem = left.describe(from);
    QFile::remove(manifestPathFor(settingsPath, record->id));
    return brought;
}

// ---- recovery ------------------------------------------------------------------------------

Recovery recoverRename(const QString &settingsPath, const Saved &saved, const MoveRecord &record)
{
    Recovery recovery;
    const bool switched = saved.folder == record.to;
    const Identity folder{record.fromDevice, record.fromInode};
    const bool atFrom = identityAt(record.from) == folder;
    const bool atTo = identityAt(record.to) == folder;
    // The lock of whichever side holds the folder now; a running move
    // holds it (its lock file moves along with the rename), and then
    // nothing is touched.
    HeldLock held;
    if (atFrom || atTo) {
        held = lockFolder(atFrom ? record.from : record.to, QStringLiteral("tavern (recovering a folder move)"));
        if (!held.lock) {
            recovery.moving = held.kind != QLatin1String("io");
            recovery.message = held.error;
            if (!recovery.moving)
                recovery.problem = held.error;
            return recovery;
        }
    }
    recovery.acted = true;
    QString finalFolder;
    if (atTo) {
        finalFolder = record.to;
        recovery.message = switched ? QStringLiteral("the move to %1 had ended").arg(record.to)
                                    : QStringLiteral("the folder was moved to %1 before Tavern stopped; the settings now name it").arg(record.to);
    } else if (atFrom && !switched) {
        recovery.message = QStringLiteral("the move to %1 had not started; nothing changed").arg(record.to);
    } else {
        // Neither place holds the folder (a disk that is not connected):
        // nothing is touched and the record stays for the next start.
        recovery.problem = QStringLiteral("neither %1 nor %2 is the Tavern folder that was being moved (is its disk connected?); nothing was "
                                          "changed, and the next start looks again")
                               .arg(record.from, record.to);
        return recovery;
    }
    held.lock.reset();
    if (atTo)
        tidyMovedLock(record.to);
    if (const QString written = finishJournal(settingsPath, record, true, finalFolder); !written.isEmpty())
        recovery.problem = written;
    return recovery;
}

Recovery recoverCopy(const QString &settingsPath, const Saved &saved, const MoveRecord &record, const std::function<void(QStringView)> &checkpoint)
{
    Recovery recovery;
    const bool switched = saved.folder == record.to;
    const Identity folder{record.fromDevice, record.fromInode};
    const Identity staging{record.stagingDevice, record.stagingInode};
    int error = 0;
    const fs::Fd fromFd = tree::openFolder(record.from, &error);
    const bool atFrom = fromFd.valid() && tree::identityOf(fromFd.get()) == folder;
    const std::optional<tree::Manifest> manifest = readManifest(manifestPathFor(settingsPath, record.id), record.manifest);
    HeldLock held;
    if (atFrom) {
        held = lockFolder(record.from, QStringLiteral("tavern (recovering a folder move)"));
        if (!held.lock) {
            recovery.moving = held.kind != QLatin1String("io");
            recovery.message = held.error;
            if (!recovery.moving)
                recovery.problem = held.error;
            return recovery;
        }
    }
    recovery.acted = true;
    const fs::Fd parent = openParent(record.to);
    if (!switched) {
        // The old folder is the one in use; it must be there before anything
        // of the copy goes (the copy may be the only one that can be reached).
        if (!atFrom) {
            recovery.problem = QStringLiteral("the Tavern folder %1 is not there (is its disk connected?); nothing was changed, and the next "
                                              "start looks again")
                                   .arg(record.from);
            return recovery;
        }
        if (parent.valid() && !record.staging.isEmpty()) {
            if (staging.valid()) {
                if (const Status removed = tree::removeOwnedDirectory(parent.get(), record.staging, staging, parentPath(record.to) + u'/' + record.staging);
                    !removed)
                    recovery.problem = removed.error().message;
            } else {
                // Made but not yet recorded: still empty.
                ::unlinkat(parent.get(), native(record.staging).constData(), AT_REMOVEDIR);
            }
            // Placed under the final name but not switched to: what the copy
            // made there goes, by its manifest; an empty folder that was
            // there before comes back.
            if (staging.valid() && identityIn(parent.get(), lastName(record.to)) == staging) {
                QString why;
                if (!manifest)
                    why = QStringLiteral("the copy %1 is left as it is: the list of what it holds is missing").arg(record.to);
                else if (tree::removeCopy(parent.get(), lastName(record.to), staging, *manifest, {QLatin1String(markerName)}, record.to, &why)
                         && !record.createdTarget)
                    ::mkdirat(parent.get(), native(lastName(record.to)).constData(), 0755);
                if (!why.isEmpty())
                    recovery.problem = why;
            }
        }
        if (!parent.valid() && !record.staging.isEmpty())
            recovery.problem = QStringLiteral("the place of the copy, %1, cannot be reached; whatever the stopped copy left there (%2) stays")
                                   .arg(parentPath(record.to), record.staging);
        recovery.message = QStringLiteral("the move to %1 was stopped; everything stays in %2").arg(record.to, record.from);
    } else {
        // The settings name the copy: it must be there and be the copy this
        // move made (its identity and its marker) before anything of the old
        // folder goes (third review T1).
        const fs::Fd toFd = tree::openFolder(record.to, &error);
        const bool proven = toFd.valid() && staging.valid() && tree::identityOf(toFd.get()) == staging && markerOf(toFd.get()).move == record.id;
        if (!proven) {
            recovery.problem = QStringLiteral("the Tavern folder %1 cannot be opened or is not the copy that was made (is its disk connected?); "
                                              "the old folder %2 and the record of the move are kept, and the next start looks again")
                                   .arg(record.to, record.from);
            return recovery;
        }
        if (atFrom) {
            if (!manifest) {
                recovery.problem = QStringLiteral("the old folder %1 is kept: the list of what was copied is missing; remove it by hand once you "
                                                  "have checked %2")
                                       .arg(record.from, record.to);
                held.lock.reset();
            } else {
                LoginLock login;
                if (const QString locked = login.take(fromFd.get()); !locked.isEmpty()) {
                    recovery.problem = locked;
                    return recovery;
                }
                tree::Control control;
                control.checkpoint = checkpoint;
                control.point = QStringLiteral("move-removing");
                tree::Removed removed = tree::removeVerified(fromFd.get(), record.from, *manifest, control);
                removed.added.removeAll(sideName() + QStringLiteral("/") + QLatin1String(lockFileName));
                removed.added.removeAll(sideName());
                tidyOldFolder(fromFd.get(), record.from, folder, held);
                login.release();
                recovery.problem = removed.describe(record.from);
            }
        }
        recovery.message = QStringLiteral("the move to %1 is finished").arg(record.to);
    }
    held.lock.reset();
    if (const QString written = finishJournal(settingsPath, record, true); !written.isEmpty() && recovery.problem.isEmpty())
        recovery.problem = written;
    return recovery;
}

Recovery recoverLocked(const QString &settingsPath, const Saved &saved, const std::function<void(QStringView)> &checkpoint)
{
    Recovery recovery;
    if (saved.move) {
        recovery = saved.move->method == MoveRecord::Method::Rename ? recoverRename(settingsPath, saved, *saved.move)
                                                                    : recoverCopy(settingsPath, saved, *saved.move, checkpoint);
        if (recovery.moving || readSaved(settingsPath).move)
            return recovery;
    }
    const Saved now = readSaved(settingsPath);
    if (!now.storeFrom.isEmpty() && now.unreadable.isEmpty()) {
        if (now.folder.isEmpty()) {
            static_cast<void>(editSettingsFile(settingsPath, [](QJsonObject &object) {
                object.remove(QStringLiteral("storeFrom"));
                object.remove(QStringLiteral("storeMove"));
            }));
            return recovery;
        }
        HeldLock held = lockFolder(now.folder, QStringLiteral("tavern (bringing the store in)"));
        if (!held.lock && held.kind != QLatin1String("io")) {
            recovery.moving = true;
            recovery.message = held.error;
            return recovery;
        }
        recovery.acted = true;
        const Brought brought = bringStore(settingsPath, now, checkpoint);
        if (!brought.problem.isEmpty())
            recovery.problem = recovery.problem.isEmpty() ? brought.problem : recovery.problem + QStringLiteral("; ") + brought.problem;
        if (!brought.again) {
            const QString written = editSettingsFile(settingsPath, [](QJsonObject &object) {
                object.remove(QStringLiteral("storeFrom"));
                object.remove(QStringLiteral("storeMove"));
            });
            if (!written.isEmpty() && recovery.problem.isEmpty())
                recovery.problem = written;
        }
    }
    return recovery;
}

QString kindOfCheck(const FolderCheck &check)
{
    return nameOf(check.refusal != Finding::None ? check.refusal : check.warning);
}

} // namespace

QList<Places> protectedPlacesFor(const Layout &layout)
{
    QList<Places> places;
    if (layout.chosen())
        places.append(layout.places);
    const FoundInstall found = findEarlierInstall();
    if (found.any())
        places.append(found.places);
    return places;
}

Recovery recoverInterrupted(const QString &settingsPath, const std::function<void(QStringView)> &checkpoint)
{
    QString error;
    const auto lock = SettingsLock::take(settingsPath, &error);
    if (!lock) {
        Recovery recovery;
        recovery.problem = error;
        return recovery;
    }
    const Saved saved = readSaved(settingsPath);
    if (!saved.unreadable.isEmpty() || (!saved.move && saved.storeFrom.isEmpty()))
        return {};
    return recoverLocked(settingsPath, saved, checkpoint);
}

ChoiceOutcome chooseFolder(const QString &settingsPath, const QString &folder, bool acceptWarning,
                           const std::function<void(QStringView)> &checkpoint, const CheckContext &checkContext)
{
    ChoiceOutcome outcome;
    const Saved before = readSaved(settingsPath);
    const Layout layout = resolve(Overrides{settingsPath, {}, {}, {}, {}, {}});
    if (layout.source == Source::Moving || layout.source == Source::Unreadable) {
        outcome.kind = layout.source == Source::Moving ? QStringLiteral("moving") : QStringLiteral("settings");
        outcome.error = layout.problem;
        return outcome;
    }
    CheckContext context = checkContext;
    context.purpose = CheckContext::Purpose::Choose;
    context.protectedPlaces = protectedPlacesFor(layout);
    // The folder of an earlier install holds that install: only the places
    // of the layout in use are kept out.
    const FolderCheck check = checkFolder(folder, context);
    outcome.folder = check.asked;
    const auto alreadyChosen = [&outcome, &check](const QString &current, bool oldShape) {
        outcome.kind = QStringLiteral("already-chosen");
        outcome.error = oldShape ? QStringLiteral("Tavern already uses the earlier install in %1 (named by its older settings); it stays the one in "
                                                  "use. Move it with 'tavern folder --move %2' instead")
                                       .arg(shownPath(current), check.asked)
                                 : QStringLiteral("Tavern already keeps everything in %1; move it with 'tavern folder --move %2' instead")
                                       .arg(shownPath(current), check.asked);
        return outcome;
    };
    // Old-shape settings whose places make a folder: that folder is the one
    // in use, and choosing another would leave the install behind (third
    // review T15).
    if (layout.source == Source::Folder && layout.folder != check.asked)
        return alreadyChosen(layout.folder, layout.derivedFromOldShape);
    if (!check.ok() || (check.warning != Finding::None && !acceptWarning)) {
        outcome.kind = kindOfCheck(check);
        outcome.finding = check.ok() ? check.warning : check.refusal;
        outcome.error = sentenceOf(outcome.finding, shownPath(check.asked), shownPath(check.real));
        return outcome;
    }
    hit(checkpoint, u"folder-checked");
    const FoundInstall found = findEarlierInstall();
    const QString newStore = placesIn(check.asked).store;
    // An earlier install kept where it is: its old store comes into the
    // folder (it only holds metadata between installs, but saves fetching
    // it again).
    QString storeFrom;
    if (layout.derivedFromOldShape && !layout.places.store.isEmpty() && layout.places.store != newStore)
        storeFrom = layout.places.store;
    else if (found.store && found.folder == check.asked && found.places.store != newStore)
        storeFrom = found.places.store;
    // Kept only where the places chosen are the earlier install's own.
    const Places chosen = placesIn(check.asked);
    outcome.keptEarlier = (layout.derivedFromOldShape && layout.folder == check.asked)
                       || (found.folder == check.asked && (found.game || found.token || found.home) && found.places.gameDirectory == chosen.gameDirectory
                           && found.places.gameHome == chosen.gameHome);
    outcome.foreign = check.foreign;
    {
        QString error;
        const auto lock = SettingsLock::take(settingsPath, &error);
        if (!lock) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = error;
            return outcome;
        }
        // What another Tavern wrote meanwhile wins (third review T16).
        const Saved now = readSaved(settingsPath);
        if (!now.unreadable.isEmpty()) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = now.unreadable;
            return outcome;
        }
        if (now.move) {
            outcome.kind = QStringLiteral("moving");
            outcome.error = QStringLiteral("Tavern is moving its folder right now; try again when it is done");
            return outcome;
        }
        if (!now.folder.isEmpty() && now.folder != check.asked)
            return alreadyChosen(now.folder, false);
        if (now.folder.isEmpty() && (now.custom != before.custom || before.folder != now.folder)) {
            outcome.kind = QStringLiteral("already-chosen");
            outcome.error = QStringLiteral("the settings changed while the folder was being checked; try again");
            return outcome;
        }
        if (!QDir().mkpath(check.asked)) {
            outcome.kind = QStringLiteral("io");
            outcome.error = QStringLiteral("cannot create %1").arg(check.asked);
            return outcome;
        }
        const FolderContents contents = lookInto(check.asked);
        QString folderId = contents.markerId;
        if (!contents.marker || folderId.isEmpty()) {
            folderId = newId();
            if (const QString marked = writeMarker(check.asked, {}, folderId); !marked.isEmpty()) {
                outcome.kind = QStringLiteral("io");
                outcome.error = marked;
                return outcome;
            }
        }
        const QString written = editSettingsFile(settingsPath, [&](QJsonObject &object) {
            setFolderKeys(object, check.asked, folderId);
            if (!storeFrom.isEmpty())
                object.insert(QStringLiteral("storeFrom"), storeFrom);
        });
        if (!written.isEmpty()) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = written;
            return outcome;
        }
    }
    hit(checkpoint, u"folder-chosen");
    if (!storeFrom.isEmpty()) {
        const Recovery brought = recoverInterrupted(settingsPath, checkpoint);
        if (!brought.problem.isEmpty()) {
            // The folder is chosen; only the old store's metadata could not
            // come along, which the next install fetches again.
            outcome.error = brought.problem;
        }
    }
    outcome.ok = true;
    return outcome;
}

namespace {

struct Mover {
    explicit Mover(const MoveRequest &given) : request(given) {}
    const MoveRequest &request;
    MoveOutcome outcome;
    MoveRecord record;
    // Declared before the locks, so it is closed after them.
    fs::Fd fromFd;
    HeldLock held;
    LoginLock login;
    Identity folder;
    tree::Manifest manifest;

    MoveOutcome refuse(const QString &kind, const QString &error)
    {
        outcome.ok = false;
        outcome.kind = kind;
        outcome.error = error;
        return outcome;
    }

    void progress(MoveProgress::Stage stage, qint64 done, qint64 total, qint64 filesDone = 0, qint64 filesTotal = 0) const
    {
        if (request.onProgress)
            request.onProgress(MoveProgress{stage, done, total, filesDone, filesTotal});
    }

    tree::Control control(const QString &point, MoveProgress::Stage stage)
    {
        tree::Control control;
        control.cancel = request.cancel;
        control.stop = request.stop;
        control.checkpoint = request.checkpoint;
        control.point = point;
        const qint64 total = stage == MoveProgress::Stage::Removing ? 0 : manifest.bytes;
        const qint64 files = stage == MoveProgress::Stage::Removing ? 0 : manifest.files;
        control.progress = [this, stage, total, files](qint64 bytes, qint64 done) { progress(stage, bytes, total, done, files); };
        return control;
    }

    MoveOutcome done(const QString &note = {})
    {
        if (const QString written = finishJournal(request.settingsPath, record, false); !written.isEmpty())
            outcome.error = note.isEmpty() ? written : note + QStringLiteral("; ") + written;
        else
            outcome.error = note;
        hit(request.checkpoint, u"move-done");
        progress(MoveProgress::Stage::Done, 0, 0);
        outcome.ok = true;
        return outcome;
    }

    // ---- one file system --------------------------------------------------------------

    MoveOutcome rename(bool targetExists)
    {
        if (!QDir().mkpath(parentPath(record.to))) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), QStringLiteral("cannot create %1").arg(parentPath(record.to)));
        }
        // Over an empty folder rename(2) replaces it; else nothing may be
        // there.
        const int renamed = targetExists ? ::rename(native(record.from).constData(), native(record.to).constData())
                                         : ::renameat2(AT_FDCWD, native(record.from).constData(), AT_FDCWD, native(record.to).constData(), RENAME_NOREPLACE);
        if (renamed != 0) {
            const int why = errno;
            if (why == EXDEV) {
                // Another mount of the same disk after all: copied instead.
                record.method = MoveRecord::Method::Copy;
                outcome.copied = true;
                if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty()) {
                    static_cast<void>(finishJournal(request.settingsPath, record, false));
                    return refuse(QStringLiteral("settings"), written);
                }
                return copy(targetExists);
            }
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(record.from, record.to, systemText(why)));
        }
        hit(request.checkpoint, u"move-renamed");
        // The settings name the new place; the journal stays until the lock
        // that came along is tidied, so a kill in between is finished by the
        // next start.
        const SettingsWrite switched = editSettingsChecked(request.settingsPath, [this](QJsonObject &object) {
            object.insert(QStringLiteral("tavernFolder"), record.to);
        });
        if (switched.state == SettingsWrite::State::Failed && readSaved(request.settingsPath).folder != record.to) {
            // The next start sees the journal and the folder at its new
            // place, and finishes this.
            return refuse(QStringLiteral("settings"), switched.error);
        }
        hit(request.checkpoint, u"move-switched");
        // The saved login's lock goes with the switch: the folder at its new
        // place is the one in use now; a login that waited on the old path
        // finds the folder gone from it (src/game/tokenplace.h).
        login.release();
        held.lock.reset();
        tidyMovedLock(record.to);
        return done();
    }

    // ---- across file systems --------------------------------------------------------------

    void dropStaging(int parent, const Identity &staging)
    {
        if (staging.valid())
            static_cast<void>(tree::removeOwnedDirectory(parent, record.staging, staging, parentPath(record.to) + u'/' + record.staging));
        else
            ::unlinkat(parent, native(record.staging).constData(), AT_REMOVEDIR);
    }

    MoveOutcome copy(bool targetExists)
    {
        record.staging = QStringLiteral(".") + lastName(record.to) + QStringLiteral(".tavern-move-") + record.id;
        if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty()) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("settings"), written);
        }
        if (!QDir().mkpath(parentPath(record.to))) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), QStringLiteral("cannot create %1").arg(parentPath(record.to)));
        }
        const fs::Fd parent = openParent(record.to);
        if (!parent.valid() || tree::isWithin(parent.get(), folder)) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("inside-current"), QStringLiteral("%1 lies inside the Tavern folder itself; choose a folder outside it").arg(record.to));
        }
        const QString stagingShown = parentPath(record.to) + u'/' + record.staging;
        // The staging directory: made here, exclusively, private from its
        // first moment (third review T2, T11).
        if (::mkdirat(parent.get(), native(record.staging).constData(), 0700) != 0) {
            const int why = errno;
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), QStringLiteral("cannot create %1: %2").arg(stagingShown, systemText(why)));
        }
        const fs::Fd staging = tree::openChild(parent.get(), record.staging);
        const Identity stagingId = tree::identityOf(staging.get());
        record.stagingDevice = stagingId.device;
        record.stagingInode = stagingId.inode;
        const auto rollBack = [&](const QString &kind, const QString &error) {
            dropStaging(parent.get(), stagingId);
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            outcome.cancelled = kind == QLatin1String("cancelled");
            return refuse(kind, outcome.cancelled ? QStringLiteral("cancelled; everything stays in %1").arg(record.from) : error);
        };
        if (!staging.valid())
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot open %1").arg(stagingShown));
        if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty())
            return rollBack(QStringLiteral("settings"), written);
        hit(request.checkpoint, u"move-staged");
        // Its marker names this move from the start.
        {
            const QByteArray bytes = markerBytes(record.id, markerOf(fromFd.get()).id);
            const fs::Fd marker(::openat(staging.get(), markerName, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
            if (!marker.valid() || ::write(marker.get(), bytes.constData(), std::size_t(bytes.size())) != bytes.size() || ::fsync(marker.get()) != 0)
                return rollBack(QStringLiteral("io"), QStringLiteral("cannot write the marker of %1: %2").arg(stagingShown, systemText(errno)));
        }
        progress(MoveProgress::Stage::Copying, 0, manifest.bytes, 0, manifest.files);
        tree::Outcome copied = tree::copyTree(fromFd.get(), record.from, staging.get(), stagingShown, manifest,
                                              control(QStringLiteral("move-copying"), MoveProgress::Stage::Copying));
        if (copied.ok()) {
            progress(MoveProgress::Stage::Comparing, 0, manifest.bytes, 0, manifest.files);
            copied = tree::verifyCopy(fromFd.get(), record.from, staging.get(), stagingShown, manifest,
                                      control({}, MoveProgress::Stage::Comparing));
        }
        if (!copied.ok())
            return rollBack(copied.kind, copied.error);
        outcome.bytes = manifest.bytes;
        hit(request.checkpoint, u"move-compared");
        // What was copied and checked, kept where it does not move.
        {
            const QByteArray bytes = manifest.toJson();
            const SettingsWrite written = writeFileChecked(manifestPathFor(request.settingsPath, record.id), bytes, 0600);
            if (written.state == SettingsWrite::State::Failed)
                return rollBack(QStringLiteral("io"), written.error);
            record.manifest = sha256Of(bytes);
            if (const QString journal = writeRecord(request.settingsPath, record); !journal.isEmpty())
                return rollBack(QStringLiteral("settings"), journal);
        }
        hit(request.checkpoint, u"move-marked");
        // Placed under its final name: over an empty folder that was there
        // (which fails if anything came into it), else where nothing is.
        const QByteArray finalName = native(lastName(record.to));
        const int placed = targetExists ? ::renameat(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData())
                                        : ::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_NOREPLACE);
        if (placed != 0)
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(errno)));
        static_cast<void>(::fsync(parent.get()));
        hit(request.checkpoint, u"move-placed");
        const auto unplace = [&](const QString &kind, const QString &error) {
            QString why;
            if (tree::removeCopy(parent.get(), lastName(record.to), stagingId, manifest, {QLatin1String(markerName)}, record.to, &why) && targetExists)
                ::mkdirat(parent.get(), finalName.constData(), 0755);
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(kind, why.isEmpty() ? error : error + QStringLiteral("; ") + why);
        };
        if (identityIn(parent.get(), lastName(record.to)) != stagingId)
            return unplace(QStringLiteral("io"), QStringLiteral("%1 is not the copy that was made").arg(record.to));

        // The switch. A write that did not happen leaves the old folder in
        // use; one whose flush is uncertain leaves the old folder and the
        // journal for the next start (third review T17).
        const SettingsWrite switched = editSettingsChecked(request.settingsPath, [this](QJsonObject &object) {
            object.insert(QStringLiteral("tavernFolder"), record.to);
        });
        if (switched.state == SettingsWrite::State::Failed) {
            const Saved now = readSaved(request.settingsPath);
            if (!now.unreadable.isEmpty())
                return refuse(QStringLiteral("settings"), QStringLiteral("%1; the settings cannot be read back, so both folders stay until the "
                                                                         "next start decides")
                                                              .arg(switched.error));
            if (now.folder != record.to)
                return unplace(QStringLiteral("settings"), switched.error);
        }
        outcome.ok = true;
        if (switched.state != SettingsWrite::State::Written) {
            QString again;
            if (!syncSettingsDirectory(request.settingsPath, &again)) {
                outcome.error = QStringLiteral("%1 is the Tavern folder now, but the settings saying so may not be on the disk yet (%2); %3 "
                                               "stays until the next start of Tavern finishes the move")
                                    .arg(record.to, switched.error, record.from);
                return outcome;
            }
        }
        hit(request.checkpoint, u"move-switched");
        progress(MoveProgress::Stage::Removing, 0, 0);
        // The old folder: only what was copied and checked, and only while
        // it is still what was checked; the locks held until it is gone.
        tree::Removed removed = tree::removeVerified(fromFd.get(), record.from, manifest,
                                                     control(QStringLiteral("move-removing"), MoveProgress::Stage::Removing));
        removed.added.removeAll(sideName() + QStringLiteral("/") + QLatin1String(lockFileName));
        removed.added.removeAll(sideName());
        tidyOldFolder(fromFd.get(), record.from, folder, held);
        login.release();
        return done(removed.describe(record.from));
    }

    MoveOutcome run()
    {
        progress(MoveProgress::Stage::Preparing, 0, 0);
        Layout layout = resolve(Overrides{request.settingsPath, {}, {}, {}, {}, {}});
        if (layout.source == Source::Moving || layout.source == Source::Unreadable)
            return refuse(layout.source == Source::Moving ? QStringLiteral("install-running") : QStringLiteral("settings"), layout.problem);
        if (layout.source == Source::Custom)
            return refuse(QStringLiteral("custom-locations"),
                          QStringLiteral("Tavern uses separate places named in %1, not one folder; choose a folder first").arg(layout.settingsPath));
        if (layout.source != Source::Folder)
            return refuse(QStringLiteral("no-folder"), notChosenMessage(findEarlierInstall()));
        if (layout.derivedFromOldShape) {
            const ChoiceOutcome kept = chooseFolder(request.settingsPath, layout.folder, true, request.checkpoint, request.checkContext);
            if (!kept.ok)
                return refuse(kept.kind, kept.error);
            layout = resolve(Overrides{request.settingsPath, {}, {}, {}, {}, {}});
        }
        const QString from = layout.folder;
        outcome.from = from;
        if (!request.expectedFrom.isEmpty() && absolutePath(request.expectedFrom) != from)
            return refuse(QStringLiteral("folder-changed"),
                          QStringLiteral("the Tavern folder is %1 now, not %2; nothing was moved").arg(from, absolutePath(request.expectedFrom)));
        if (readSaved(request.settingsPath).move)
            return refuse(QStringLiteral("unfinished-move"),
                          QStringLiteral("an earlier move of the folder is not finished (%1); start Tavern again once its disks are connected")
                              .arg(layout.problem));
        int error = 0;
        fromFd = tree::openFolder(from, &error);
        if (!fromFd.valid())
            return error == ELOOP ? refuse(QStringLiteral("not-tavern-folder"), QStringLiteral("%1 is a link now, not the Tavern folder").arg(from))
                                  : refuse(QStringLiteral("io"), QStringLiteral("the Tavern folder %1 is not there").arg(from));
        folder = tree::identityOf(fromFd.get());
        // Before any lock: a settings file inside the folder would wait on
        // its own lock, or move away from under its own path (T14).
        if (settingsInside(request.settingsPath, fromFd.get(), from))
            return refuse(QStringLiteral("settings-inside"),
                          QStringLiteral("the settings file %1 lies inside the Tavern folder %2, so it would move with it; keep the settings "
                                         "outside the folder (the default is %3) and move again")
                              .arg(request.settingsPath, from, defaultSettingsPath()));
        // The folder that was chosen, by its own evidence (T6).
        const Evidence evidence = evidenceOf(fromFd.get());
        const Saved saved = readSaved(request.settingsPath);
        if (!evidence.tavern || (!saved.folderId.isEmpty() && evidence.marker.id != saved.folderId))
            return refuse(QStringLiteral("not-tavern-folder"),
                          QStringLiteral("%1 is not the Tavern folder that was chosen (another folder took its place); nothing was moved").arg(from));
        if (!evidence.foreign.isEmpty())
            return refuse(QStringLiteral("foreign-files"),
                          QStringLiteral("%1 also holds files that are not Tavern's (%2); move them out of the folder first, so nothing of yours "
                                         "moves along unasked")
                              .arg(from, evidence.foreign.join(QStringLiteral(", "))));
        // The installer's side directory: a real directory of the folder,
        // not a link or a mount point (T4).
        struct stat side{}, root{};
        const bool hasSide = fs::statAt(fromFd.get(), native(sideName()), side);
        if (hasSide && (!S_ISDIR(side.st_mode) || !tree::openChild(fromFd.get(), sideName()).valid()))
            return refuse(QStringLiteral("unsafe-side"),
                          QStringLiteral("%1/%2 is a link or a mount point, not the installer's own folder; Tavern does not move through it. "
                                         "Remove it and move again")
                              .arg(from, sideName()));
        ::fstat(fromFd.get(), &root);

        CheckContext context = request.checkContext;
        context.purpose = CheckContext::Purpose::Move;
        context.currentFolder = from;
        context.protectedPlaces = protectedPlacesFor(layout);
        const FolderCheck check = checkFolder(request.to, context);
        outcome.to = check.asked;
        if (!check.ok()) {
            outcome.finding = check.refusal;
            return refuse(nameOf(check.refusal), sentenceOf(check.refusal, shownPath(check.asked), shownPath(check.real)));
        }
        // Apart from the folder by identity, not only by the path's text: a
        // bind mount or a link can show the folder at another path (T18).
        QString nearest = parentPath(check.asked);
        while (nearest != QLatin1String("/") && !QFileInfo::exists(nearest))
            nearest = parentPath(nearest);
        const fs::Fd nearestFd(::open(native(nearest).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (!nearestFd.valid())
            return refuse(QStringLiteral("io"), QStringLiteral("cannot open %1: %2").arg(nearest, systemText(errno)));
        if (tree::isWithin(nearestFd.get(), folder)) {
            outcome.finding = Finding::InsideCurrent;
            return refuse(nameOf(Finding::InsideCurrent), sentenceOf(Finding::InsideCurrent, shownPath(check.asked), shownPath(check.real)));
        }
        bool sameMount = mountOf(nearestFd.get()) == mountOf(fromFd.get());
        if (check.exists) {
            const fs::Fd target = tree::openFolder(check.asked);
            const fs::Fd above = openParent(check.asked);
            if (!target.valid() || !above.valid())
                return refuse(QStringLiteral("io"), QStringLiteral("cannot open %1").arg(check.asked));
            if (!fs::sameMount(above.get(), target.get()))
                return refuse(QStringLiteral("target-is-mount"),
                              QStringLiteral("%1 is a disk's own top folder (a mount point); choose a new folder inside it, such as %1/Tavern")
                                  .arg(check.asked));
            sameMount = mountOf(target.get()) == mountOf(fromFd.get());
        }

        held = lockFolder(from, request.command);
        if (!held.lock)
            return refuse(held.kind, held.error);
        // Still the folder that was checked, and the lock made inside it.
        {
            const fs::Fd again = tree::openFolder(from);
            struct stat lockStatus{};
            const int lockFd = fs::openBeneath(fromFd.get(), native(sideName() + QStringLiteral("/lock")), O_PATH);
            const bool lockInside = lockFd >= 0 && ::fstat(lockFd, &lockStatus) == 0 && S_ISREG(lockStatus.st_mode);
            if (lockFd >= 0)
                ::close(lockFd);
            if (!again.valid() || tree::identityOf(again.get()) != folder)
                return refuse(QStringLiteral("not-tavern-folder"), QStringLiteral("%1 changed while the move was being prepared; try again").arg(from));
            if (!lockInside)
                return refuse(QStringLiteral("unsafe-side"), QStringLiteral("the lock of %1 is not inside the folder; nothing was moved").arg(from));
        }
        if (const QString locked = login.take(fromFd.get()); !locked.isEmpty())
            return refuse(QStringLiteral("io"), locked);

        // What there is to move, before anything is written: a mount point,
        // a device or another user's entry in the folder is a refusal (T18).
        tree::ScanOptions options;
        const QString lockEntry = sideName() + QStringLiteral("/") + QLatin1String(lockFileName);
        options.skip = {lockEntry};
        options.ownCopy = {QLatin1String(markerName)};
        options.dropWhenOnlySkipped = {sideName()};
        // The times the move's own lock changed are the copy's as they were.
        options.copyMtimes = {{QStringLiteral("."), qint64(root.st_mtim.tv_sec) * 1000000000 + root.st_mtim.tv_nsec}};
        if (hasSide)
            options.copyMtimes.append({sideName(), qint64(side.st_mtim.tv_sec) * 1000000000 + side.st_mtim.tv_nsec});
        manifest.id = newId();
        if (const tree::Outcome scanned = tree::scanTree(fromFd.get(), from, options, manifest); !scanned.ok())
            return refuse(scanned.kind, scanned.error);

        record.id = manifest.id;
        record.from = from;
        record.to = check.asked;
        record.method = sameMount ? MoveRecord::Method::Rename : MoveRecord::Method::Copy;
        record.createdTarget = !check.exists;
        record.fromDevice = folder.device;
        record.fromInode = folder.inode;
        outcome.copied = record.method == MoveRecord::Method::Copy;
        {
            QString why;
            const auto lock = SettingsLock::take(request.settingsPath, &why);
            if (!lock)
                return refuse(QStringLiteral("settings"), why);
            const Saved now = readSaved(request.settingsPath);
            if (now.folder != from || now.move)
                return refuse(QStringLiteral("settings"), QStringLiteral("the settings changed while the move was being prepared; try again"));
            if (const QString written = editSettingsFile(request.settingsPath, [this](QJsonObject &object) {
                    object.insert(QStringLiteral("folderMove"), record.toJson());
                });
                !written.isEmpty())
                return refuse(QStringLiteral("settings"), written);
        }
        hit(request.checkpoint, u"move-recorded");
        return record.method == MoveRecord::Method::Rename ? rename(check.exists) : copy(check.exists);
    }
};

} // namespace

MoveOutcome moveFolder(const MoveRequest &request)
{
    Mover mover(request);
    return mover.run();
}

} // namespace tavern::locations
