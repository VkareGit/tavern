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
#include <grp.h>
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

// A group's name (getgrgid_r(3)), or its number when it has none here.
QString groupName(gid_t gid)
{
    struct group entry{};
    struct group *found = nullptr;
    char buffer[4096];
    if (::getgrgid_r(gid, &entry, buffer, sizeof buffer, &found) == 0 && found && found->gr_name)
        return QString::fromLocal8Bit(found->gr_name);
    return QString::number(gid);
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
// it for a moment); any other failure is a refusal.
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
// nearest existing directory of its path, walked up.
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

// ---- reaching a place, and making a step last -----------------------------------

// The parent of `path`, opened by its path, and whether it is the very
// directory the journal recorded. With no recorded
// identity (a journal of an earlier Tavern), a parent on `device` is taken.
struct Parent {
    fs::Fd fd;
    bool reached = false;
    QString why;
};

Parent reachParent(const QString &path, const Identity &recorded, quint64 device = 0)
{
    Parent parent;
    const QString shown = parentPath(path);
    parent.fd = fs::Fd(::open(native(shown).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!parent.fd.valid()) {
        parent.why = QStringLiteral("%1 cannot be reached (%2)").arg(shown, systemText(errno));
        return parent;
    }
    const Identity now = tree::identityOf(parent.fd.get());
    if (recorded.valid() ? now == recorded : (device == 0 || now.device == device)) {
        parent.reached = true;
        return parent;
    }
    parent.why = QStringLiteral("%1 is not the folder it was when the move began (an empty mount point of a disk that is not connected?)").arg(shown);
    return parent;
}

// Creates the missing directories of `path` (0777 less the umask, as
// mkdir -p does), each flushed in its parent, so a rename into the last one
// does not outlive the directory it went into. Empty, or why not.
QString makePathDurably(const QString &path)
{
    QStringList missing;
    QString existing = QDir::cleanPath(path);
    while (existing != QLatin1String("/") && !QFileInfo(existing).isDir()) {
        missing.prepend(existing);
        existing = parentPath(existing);
    }
    for (const QString &directory : missing) {
        if (::mkdir(native(directory).constData(), 0777) != 0 && errno != EEXIST)
            return QStringLiteral("cannot create %1: %2").arg(directory, systemText(errno));
        const fs::Fd above = openParent(directory);
        QString why;
        if (!above.valid() || !syncDirectoryAt(above.get(), parentPath(directory), &why))
            return above.valid() ? why : QStringLiteral("cannot open %1").arg(parentPath(directory));
    }
    return {};
}

// fsync(2) of the directories holding `a` and `b` (one rename's two
// parents): the rename lasts once this returns empty.
QString syncParents(const QString &a, const QString &b)
{
    for (const QString &path : {a, b}) {
        const fs::Fd parent = openParent(path);
        QString why;
        if (!parent.valid())
            return QStringLiteral("cannot open %1: %2").arg(parentPath(path), systemText(errno));
        if (!syncDirectoryAt(parent.get(), parentPath(path), &why))
            return why;
        if (parentPath(a) == parentPath(b))
            break;
    }
    return {};
}

// "; among them is a copy of the saved login" when a list of kept entries
// holds the saved login (a login that waited may have
// been written there).
QString loginNote(const QStringList &kept)
{
    for (const QString &entry : kept)
        if (entry == QLatin1String(".hearthstone.tavern-token"))
            return QStringLiteral("; among them is a copy of the saved login (.hearthstone.tavern-token)");
    return {};
}

// What a removal names as added: the person's own entries beside Tavern's
// in the old folder were never the move's, and are no news.
void dropForeign(tree::Removed &removed)
{
    removed.added.removeIf([](const QString &path) { return !path.contains(QLatin1Char('/')) && !isOwnName(path); });
    removed.added.removeAll(sideName() + QStringLiteral("/") + QLatin1String(lockFileName));
    removed.added.removeAll(sideName());
}

// ---- the manifest file -------------------------------------------------------------

// Beside the settings file, which does not move with the folder: the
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
// "store" the folder has already, and whatever was under other names, stay.
// The old store's own lock is held throughout, so no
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
        // Gone already (a rename that a kill interrupted right after): made
        // to last before the record goes.
        if (error != ENOENT) {
            brought.problem = QStringLiteral("the earlier store %1 cannot be opened (%2); it stays where it is").arg(from, systemText(error));
            return brought;
        }
        QString why;
        if (const fs::Fd oldParent = openParent(from);
            !syncDirectoryAt(folderFd.get(), folder, &why) || (oldParent.valid() && !syncDirectoryAt(oldParent.get(), parentPath(from), &why))) {
            brought.problem = why;
            brought.again = true;
        }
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
                hit(checkpoint, u"store-renamed");
                // On the disk in both parents before the record of it goes,
                // so a power cut cannot lose the store between them; else the record stays for the next
                // start, which flushes again.
                QString why;
                if (!syncDirectoryAt(folderFd.get(), folder, &why) || !syncDirectoryAt(oldParent.get(), parentPath(from), &why)) {
                    brought.problem = QStringLiteral("the store moved into %1, but %2; the next start of Tavern finishes it").arg(folder, why);
                    brought.again = true;
                    return brought;
                }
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

// What stays where it is when the record of `record` is dropped without
// finishing it (forgetMove, and every pending sentence).
QString leftBehindOf(const MoveRecord &record, bool switched)
{
    if (record.method == MoveRecord::Method::Entries)
        return QStringLiteral("Tavern's own entries of the folder, wherever the stopped move left them: in %1, in the hidden folder %2/%3 or "
                              "in %4; they may hold the game and the saved login")
            .arg(record.from, parentPath(record.to), record.staging, record.to);
    if (record.method == MoveRecord::Method::Rename)
        return QStringLiteral("nothing of the move's own; the folder itself was found neither in %1 nor in %2, and the settings keep naming %3")
            .arg(record.from, record.to, switched ? record.to : record.from);
    if (switched)
        return QStringLiteral("the old folder %1, which may still hold the game, the game's home and a copy of the saved login").arg(record.from);
    if (record.staging.isEmpty())
        return QStringLiteral("nothing of the move's own");
    return QStringLiteral("whatever the stopped copy left in %1: the hidden folder %1/%2, or a copy at %3, which may hold the game and a copy of "
                          "the saved login")
        .arg(parentPath(record.to), record.staging, record.to);
}

// The journal stays: what waits, and where, in the result (the rule in
// foldermove.h). `why` says what is wrong; `waitingFor` is the place.
Recovery pendingRecovery(const MoveRecord &record, bool switched, const QString &why, const QString &waitingFor,
                         const QString &until = {})
{
    Recovery recovery;
    recovery.acted = true;
    PendingMove pending;
    pending.from = record.from;
    pending.to = record.to;
    pending.switched = switched;
    pending.waitingFor = waitingFor;
    pending.leftBehind = leftBehindOf(record, switched);
    recovery.pending = pending;
    recovery.problem = QStringLiteral("the move of the Tavern folder from %1 to %2 is not finished: %3. Waiting there: %4. %5; until then the "
                                      "Tavern folder in use, %6, works as usual. 'tavern folder --forget-move' stops waiting and leaves it "
                                      "where it is")
                           .arg(record.from, record.to, why, pending.leftBehind,
                                until.isEmpty() ? QStringLiteral("Tavern finishes the move by itself at a start once %1 can be reached").arg(waitingFor)
                                                : until,
                                switched ? record.to : record.from);
    recovery.message = recovery.problem;
    return recovery;
}

// Undoes a copy that is not switched to, in the target's parent (a
// directory proven to be the journal's): the copy placed under the new
// name by its manifest (only what is still exactly what the copy wrote),
// the empty folder that was there put back as itself, the staging
// directory by its identity. `error` is what could not be reached or
// removed (the record must stay); `notes` is what was left on purpose.
struct Undone {
    QString error;
    QString notes;
};

Undone undoCopy(int parent, const MoveRecord &record, const tree::Manifest *manifest)
{
    Undone undone;
    const Identity staging{record.stagingDevice, record.stagingInode};
    const Identity target{record.targetDevice, record.targetInode};
    const QString finalName = lastName(record.to);
    const QString stagingShown = parentPath(record.to) + u'/' + record.staging;
    QStringList notes;
    if (staging.valid() && identityIn(parent, finalName) == staging) {
        if (!manifest) {
            notes << QStringLiteral("the copy %1 is left as it is: the list of what it holds is missing").arg(record.to);
        } else {
            const tree::CopyRemoval removal = tree::removeCopy(parent, finalName, staging, *manifest, record.to);
            if (!removal.error.isEmpty())
                undone.error = removal.error;
            if (const QString said = removal.describe(record.to); !said.isEmpty())
                notes << said + loginNote(removal.changed + removal.added);
            const bool waiting = target.valid() && identityIn(parent, record.staging) == target;
            if (removal.gone && waiting) {
                // The empty folder that was there, back as itself.
                if (::renameat2(parent, native(record.staging).constData(), parent, native(finalName).constData(), RENAME_NOREPLACE) != 0)
                    undone.error = QStringLiteral("cannot put the folder %1 back from %2: %3").arg(record.to, stagingShown, systemText(errno));
            } else if (removal.gone && !record.createdTarget && !target.valid()) {
                // A journal of an earlier Tavern: a new empty folder.
                ::mkdirat(parent, native(finalName).constData(), 0755);
            } else if (!removal.gone && waiting) {
                ::unlinkat(parent, native(record.staging).constData(), AT_REMOVEDIR);
            }
        }
    }
    struct stat status{};
    if (!record.staging.isEmpty() && fs::statAt(parent, native(record.staging), status)) {
        const Identity there{quint64(status.st_dev), quint64(status.st_ino)};
        if (staging.valid() && there == staging) {
            if (const Status removed = tree::removeOwnedDirectory(parent, record.staging, staging, stagingShown); !removed)
                undone.error = removed.error().message;
        } else if (!staging.valid()) {
            // Made but not yet recorded: still empty.
            ::unlinkat(parent, native(record.staging).constData(), AT_REMOVEDIR);
        } else if (target.valid() && there == target && identityIn(parent, finalName) != staging) {
            // The empty folder waits under the staging name, the copy is not
            // in its place: it goes back.
            if (::renameat2(parent, native(record.staging).constData(), parent, native(finalName).constData(), RENAME_NOREPLACE) != 0)
                notes << QStringLiteral("the folder that was at %1 is kept as %2, as something else is at %1 now").arg(record.to, stagingShown);
        }
    } else if (!record.staging.isEmpty() && errno != ENOENT && undone.error.isEmpty()) {
        undone.error = QStringLiteral("cannot inspect %1: %2").arg(stagingShown, systemText(errno));
    }
    undone.notes = notes.join(QStringLiteral("; "));
    return undone;
}

// Method Entries (foldermove.h): Tavern's own entries put back into the old
// folder from wherever the move gathered them (the staging directory, or
// the folder already placed under the new name), each by its name and only
// into a place where nothing has that name; then what the move made in the
// target's parent goes (by identity) and an empty folder that was there
// comes back as itself. `from` is the old folder, open and proven.
Undone undoEntries(int parent, int from, const MoveRecord &record)
{
    Undone undone;
    const Identity staging{record.stagingDevice, record.stagingInode};
    const Identity target{record.targetDevice, record.targetInode};
    const QString finalName = lastName(record.to);
    const QString stagingShown = parentPath(record.to) + u'/' + record.staging;
    if (!staging.valid()) {
        // Made but not yet recorded: nothing went into it, still empty.
        if (::unlinkat(parent, native(record.staging).constData(), AT_REMOVEDIR) != 0 && errno != ENOENT && errno != ENOTEMPTY && errno != EEXIST)
            undone.error = QStringLiteral("cannot remove %1: %2").arg(stagingShown, systemText(errno));
        return undone;
    }
    const bool placed = identityIn(parent, finalName) == staging;
    const bool staged = identityIn(parent, record.staging) == staging;
    if (!placed && !staged) {
        // Nothing of the move's own in the target's parent; an empty
        // folder exchanged away and not yet back is put back.
        if (target.valid() && identityIn(parent, record.staging) == target
            && ::renameat2(parent, native(record.staging).constData(), parent, native(finalName).constData(), RENAME_NOREPLACE) != 0)
            undone.notes = QStringLiteral("the folder that was at %1 is kept as %2, as something else is at %1 now").arg(record.to, stagingShown);
        return undone;
    }
    const QString holderName = placed ? finalName : record.staging;
    const QString holderShown = placed ? record.to : stagingShown;
    int error = 0;
    const fs::Fd holder = tree::openChild(parent, holderName, &error);
    if (!holder.valid()) {
        undone.error = QStringLiteral("cannot open %1: %2").arg(holderShown, systemText(error));
        return undone;
    }
    QStringList notes;
    for (auto it = record.entries.crbegin(); it != record.entries.crend(); ++it) {
        const QByteArray name = native(*it);
        struct stat status{};
        if (!fs::statAt(holder.get(), name, status)) {
            if (errno != ENOENT && undone.error.isEmpty())
                undone.error = QStringLiteral("cannot inspect %1/%2: %3").arg(holderShown, *it, systemText(errno));
            continue;
        }
        if (::renameat2(holder.get(), name.constData(), from, name.constData(), RENAME_NOREPLACE) != 0 && undone.error.isEmpty())
            undone.error = QStringLiteral("cannot put %1/%2 back into %3: %4").arg(holderShown, *it, record.from, systemText(errno));
    }
    QString why;
    if (!syncDirectoryAt(holder.get(), holderShown, &why) || !syncDirectoryAt(from, record.from, &why)) {
        if (undone.error.isEmpty())
            undone.error = why;
    }
    if (!undone.error.isEmpty())
        return undone;
    // Only the move's own entries were in it: empty now, unless someone put
    // something there meanwhile, which stays and is named.
    const auto left = fs::namesIn(holder.get(), holderShown);
    if (!left) {
        undone.error = left.error().message;
        return undone;
    }
    bool gone = false;
    if (left->isEmpty()) {
        if (::unlinkat(parent, native(holderName).constData(), AT_REMOVEDIR) != 0) {
            undone.error = QStringLiteral("cannot remove %1: %2").arg(holderShown, systemText(errno));
            return undone;
        }
        gone = true;
    } else {
        QStringList names;
        for (const QByteArray &name : *left)
            names << tree::shownName(name);
        names.sort();
        notes << QStringLiteral("%1 is kept, as it holds what the move did not put there (%2)").arg(holderShown, names.join(QStringLiteral(", ")));
    }
    if (placed && gone) {
        if (target.valid() && identityIn(parent, record.staging) == target) {
            // The empty folder that was there, back as itself.
            if (::renameat2(parent, native(record.staging).constData(), parent, native(finalName).constData(), RENAME_NOREPLACE) != 0)
                undone.error = QStringLiteral("cannot put the folder %1 back from %2: %3").arg(record.to, stagingShown, systemText(errno));
        } else if (!record.createdTarget && !target.valid()) {
            // Placed over the empty folder without an exchange: a new one.
            ::mkdirat(parent, native(finalName).constData(), 0755);
        }
    } else if (placed && target.valid() && identityIn(parent, record.staging) == target) {
        ::unlinkat(parent, native(record.staging).constData(), AT_REMOVEDIR);
    }
    if (undone.error.isEmpty() && !syncDirectoryAt(parent, parentPath(record.to), &why))
        undone.error = why;
    undone.notes = notes.join(QStringLiteral("; "));
    return undone;
}

// The end of a method Entries move once the settings name the new place:
// any own entry still in the old folder joins the others (a move is
// switched only after all of them went, so this is a repair), the empty
// folder kept under the staging name goes, the lock that came along is
// tidied, and the old folder goes only when nothing is left in it.
QString finishEntries(int parent, int from, int to, const MoveRecord &record)
{
    QStringList problems;
    for (const QString &name : record.entries) {
        struct stat status{};
        if (!fs::statAt(from, native(name), status))
            continue;
        if (::renameat2(from, native(name).constData(), to, native(name).constData(), RENAME_NOREPLACE) != 0)
            problems << QStringLiteral("%1/%2 stays where it is (%3)").arg(record.from, name, systemText(errno));
    }
    QString why;
    if (!syncDirectoryAt(from, record.from, &why) || !syncDirectoryAt(to, record.to, &why))
        return why;
    const Identity target{record.targetDevice, record.targetInode};
    if (target.valid() && identityIn(parent, record.staging) == target
        && ::unlinkat(parent, native(record.staging).constData(), AT_REMOVEDIR) != 0)
        problems << QStringLiteral("the empty folder that was at %1 before is kept as %2/%3, as something came into it")
                        .arg(record.to, parentPath(record.to), record.staging);
    return problems.join(QStringLiteral("; "));
}

// The lock of a folder whose side directory is there now (a recovery takes
// it where the stopped move left it, and makes no side directory where
// there is none).
HeldLock lockWhereTheSideIs(const QString &folder)
{
    struct stat status{};
    if (::lstat(native(folder + QLatin1Char('/') + sideName()).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return {};
    return lockFolder(folder, QStringLiteral("tavern (recovering a folder move)"));
}

Recovery recoverEntries(const QString &settingsPath, const Saved &saved, const MoveRecord &record)
{
    Recovery recovery;
    const bool switched = saved.folder == record.to;
    const Identity folder{record.fromDevice, record.fromInode};
    const Identity staging{record.stagingDevice, record.stagingInode};
    int error = 0;
    const fs::Fd fromFd = tree::openFolder(record.from, &error);
    const bool atFrom = fromFd.valid() && tree::identityOf(fromFd.get()) == folder;
    // A running move holds the old folder's flock (the saved login's lock)
    // from before its journal until its switch: nothing is touched then.
    if (atFrom && ::flock(fromFd.get(), LOCK_EX | LOCK_NB) != 0) {
        recovery.moving = true;
        recovery.message = QStringLiteral("the Tavern folder %1 is being moved or logged into right now").arg(record.from);
        return recovery;
    }
    // Nothing was made beside the new place before its parent was
    // recorded (the move stopped right after its journal): only the old
    // folder matters then.
    const bool madeBeside = record.toParentDevice != 0 || record.toParentInode != 0;
    const Parent parent = madeBeside ? reachParent(record.to, Identity{record.toParentDevice, record.toParentInode}, record.fromDevice) : Parent{};
    if (madeBeside && !parent.reached) {
        recovery.acted = true;
        return pendingRecovery(record, switched, parent.why, parentPath(record.to));
    }
    // The lock where the side directory is now: the old folder, the
    // staging directory, or the folder under the new name.
    const QString stagingShown = parentPath(record.to) + u'/' + record.staging;
    HeldLock held;
    for (const QString &place : {record.from, stagingShown, record.to}) {
        if (place == record.from && !atFrom)
            continue;
        if (place != record.from && (!staging.valid() || identityAt(place) != staging))
            continue;
        held = lockWhereTheSideIs(place);
        if (!held.lock && !held.kind.isEmpty() && held.kind != QLatin1String("io")) {
            recovery.moving = true;
            recovery.message = held.error;
            return recovery;
        }
        if (held.lock)
            break;
    }
    recovery.acted = true;
    QStringList notes;
    if (!switched) {
        if (!atFrom)
            return pendingRecovery(record, switched, QStringLiteral("the Tavern folder %1 is not there (is its disk connected?)").arg(record.from),
                                   record.from);
        if (madeBeside) {
            const Undone undone = undoEntries(parent.fd.get(), fromFd.get(), record);
            if (!undone.error.isEmpty())
                return pendingRecovery(record, switched, undone.error, parentPath(record.to), QStringLiteral("Tavern tries again at every start"));
            if (!undone.notes.isEmpty())
                notes << undone.notes;
        }
        held.lock.reset();
        tidyMovedLock(record.from);
        recovery.message = QStringLiteral("the move to %1 was stopped; everything stays in %2").arg(record.to, record.from);
    } else {
        // The settings name the new place: the folder there must be the one
        // the move gathered into (its identity) before anything else is done.
        const fs::Fd toFd = tree::openFolder(record.to, &error);
        if (!madeBeside || !toFd.valid() || !staging.valid() || tree::identityOf(toFd.get()) != staging)
            return pendingRecovery(record, switched,
                                   QStringLiteral("the Tavern folder %1 cannot be opened or is not the folder the move made").arg(record.to),
                                   record.to);
        if (atFrom) {
            if (const QString said = finishEntries(parent.fd.get(), fromFd.get(), toFd.get(), record); !said.isEmpty())
                notes << said;
        } else {
            // The old folder was emptied and removed by the move; proven
            // gone inside its recorded parent, or the record waits.
            const Parent old = reachParent(record.from, Identity{record.fromParentDevice, record.fromParentInode}, record.fromDevice);
            if (!old.reached)
                return pendingRecovery(record, switched, old.why, parentPath(record.from));
            struct stat status{};
            if (!fs::statAt(old.fd.get(), native(lastName(record.from)), status)) {
                if (errno != ENOENT)
                    return pendingRecovery(record, switched,
                                           QStringLiteral("the old folder %1 cannot be inspected: %2").arg(record.from, systemText(errno)),
                                           record.from);
            } else if (Identity{quint64(status.st_dev), quint64(status.st_ino)} == folder) {
                // There, but it could not be opened (no permission).
                return pendingRecovery(record, switched,
                                       QStringLiteral("the old folder %1 cannot be opened: %2").arg(record.from, systemText(error)), record.from,
                                       QStringLiteral("Tavern tries again at every start"));
            }
        }
        held.lock.reset();
        tidyMovedLock(record.to);
        ::unlinkat(toFd.get(), native(sideName()).constData(), AT_REMOVEDIR);
        if (atFrom)
            if (const auto names = fs::namesIn(fromFd.get(), record.from); names && names->isEmpty())
                removeEmptyRoot(record.from, folder);
        recovery.message = QStringLiteral("the move to %1 is finished").arg(record.to);
    }
    held.lock.reset();
    recovery.problem = notes.join(QStringLiteral("; "));
    if (const QString written = finishJournal(settingsPath, record, true); !written.isEmpty() && recovery.problem.isEmpty())
        recovery.problem = written;
    return recovery;
}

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
        // The rename may still be only in memory: on the disk in both
        // parents before the settings name the new place.
        if (const QString why = syncParents(record.from, record.to); !why.isEmpty())
            return pendingRecovery(record, switched, QStringLiteral("the folder is at %1, but %2").arg(record.to, why), record.to,
                                   QStringLiteral("Tavern finishes the move by itself at a start once the disk takes it"));
        finalFolder = record.to;
        recovery.message = switched ? QStringLiteral("the move to %1 had ended").arg(record.to)
                                    : QStringLiteral("the folder was moved to %1 before Tavern stopped; the settings now name it").arg(record.to);
    } else if (atFrom) {
        // Not moved, or moved and taken back by a power cut: the settings
        // name where it is.
        finalFolder = record.from;
        recovery.message = switched ? QStringLiteral("the folder is still at %1; the settings name it again").arg(record.from)
                                    : QStringLiteral("the move to %1 had not started; nothing changed").arg(record.to);
    } else {
        // Neither place holds the folder (a disk that is not connected):
        // nothing is touched and the record stays for the next start.
        return pendingRecovery(record, switched,
                               QStringLiteral("neither %1 nor %2 is the Tavern folder that was being moved (is its disk connected?)").arg(record.from, record.to),
                               parentPath(record.from));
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
    const Identity target{record.targetDevice, record.targetInode};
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
    QStringList notes;
    if (!switched) {
        // The old folder is the one in use; it must be there before anything
        // of the copy goes (the copy may be the only one that can be reached).
        if (!atFrom)
            return pendingRecovery(record, switched, QStringLiteral("the Tavern folder %1 is not there (is its disk connected?)").arg(record.from),
                                   record.from);
        if (!record.staging.isEmpty()) {
            // The target's parent: the very directory the copy was made in,
            // or the record waits.
            const Parent parent = reachParent(record.to, Identity{record.toParentDevice, record.toParentInode}, record.stagingDevice);
            if (!parent.reached)
                return pendingRecovery(record, switched, parent.why, parentPath(record.to));
            const Undone undone = undoCopy(parent.fd.get(), record, manifest ? &*manifest : nullptr);
            if (!undone.error.isEmpty())
                return pendingRecovery(record, switched, undone.error, parentPath(record.to),
                                       QStringLiteral("Tavern tries again at every start"));
            if (!undone.notes.isEmpty())
                notes << undone.notes;
        }
        recovery.message = QStringLiteral("the move to %1 was stopped; everything stays in %2").arg(record.to, record.from);
    } else {
        // The settings name the copy: it must be there and be the copy this
        // move made (its identity and its marker) before anything of the old
        // folder goes.
        const fs::Fd toFd = tree::openFolder(record.to, &error);
        const bool proven = toFd.valid() && staging.valid() && tree::identityOf(toFd.get()) == staging && markerOf(toFd.get()).move == record.id;
        if (!proven)
            return pendingRecovery(record, switched,
                                   QStringLiteral("the Tavern folder %1 cannot be opened or is not the copy that was made (is its disk connected?); "
                                                  "the old folder %2 is kept")
                                       .arg(record.to, record.from),
                                   record.to);
        if (atFrom) {
            if (!manifest) {
                notes << QStringLiteral("the old folder %1 is kept: the list of what was copied is missing; remove it by hand once you have "
                                        "checked %2 (it may hold a copy of the saved login)")
                             .arg(record.from, record.to);
                held.lock.reset();
            } else if (const QStringList differences = tree::checkPlaced(toFd.get(), *manifest); !differences.isEmpty()) {
                // The new folder lacks something the old one has: the old
                // one stays whole.
                held.lock.reset();
                return pendingRecovery(record, switched,
                                       QStringLiteral("the new folder %1 is not what was copied (%2), so the old folder %3 is kept whole")
                                           .arg(record.to, differences.join(QStringLiteral(", ")), record.from),
                                       record.to,
                                       QStringLiteral("Put back what is missing in %1 (it is still in %2), and the next start finishes the move")
                                           .arg(record.to, record.from));
            } else {
                LoginLock login;
                if (const QString locked = login.take(fromFd.get()); !locked.isEmpty())
                    return pendingRecovery(record, switched, locked, record.from, QStringLiteral("Tavern tries again at every start"));
                tree::Control control;
                control.checkpoint = checkpoint;
                control.point = QStringLiteral("move-removing");
                tree::Removed removed = tree::removeVerified(fromFd.get(), record.from, *manifest, control);
                dropForeign(removed);
                tidyOldFolder(fromFd.get(), record.from, folder, held);
                login.release();
                if (!removed.error.isEmpty())
                    return pendingRecovery(record, switched, removed.error, record.from, QStringLiteral("Tavern tries again at every start"));
                if (const QString said = removed.describe(record.from); !said.isEmpty())
                    notes << said + loginNote(removed.changed + removed.added);
            }
        } else {
            // The old folder: proven gone inside its recorded parent, or
            // the record waits for its disk.
            const Parent parent = reachParent(record.from, Identity{record.fromParentDevice, record.fromParentInode}, record.fromDevice);
            if (!parent.reached)
                return pendingRecovery(record, switched,
                                       QStringLiteral("the old folder %1 is still to be removed, and %2").arg(record.from, parent.why),
                                       parentPath(record.from));
            struct stat status{};
            if (!fs::statAt(parent.fd.get(), native(lastName(record.from)), status)) {
                if (errno != ENOENT)
                    return pendingRecovery(record, switched,
                                           QStringLiteral("the old folder %1 cannot be inspected: %2").arg(record.from, systemText(errno)),
                                           record.from);
            } else if (Identity{quint64(status.st_dev), quint64(status.st_ino)} == folder) {
                // There, but it could not be opened (no permission).
                return pendingRecovery(record, switched,
                                       QStringLiteral("the old folder %1 cannot be opened: %2").arg(record.from, systemText(error)), record.from,
                                       QStringLiteral("Tavern tries again at every start"));
            }
        }
        // The empty folder that was at the target before, kept under the
        // staging name since the copy took its place: it goes.
        if (target.valid()) {
            const fs::Fd parent = openParent(record.to);
            if (parent.valid() && identityIn(parent.get(), record.staging) == target
                && ::unlinkat(parent.get(), native(record.staging).constData(), AT_REMOVEDIR) != 0)
                notes << QStringLiteral("the empty folder that was at %1 before is kept as %2/%3, as something came into it")
                             .arg(record.to, parentPath(record.to), record.staging);
        }
        recovery.message = QStringLiteral("the move to %1 is finished").arg(record.to);
    }
    held.lock.reset();
    recovery.problem = notes.join(QStringLiteral("; "));
    if (const QString written = finishJournal(settingsPath, record, true); !written.isEmpty() && recovery.problem.isEmpty())
        recovery.problem = written;
    return recovery;
}

Recovery recoverLocked(const QString &settingsPath, const Saved &saved, const std::function<void(QStringView)> &checkpoint)
{
    Recovery recovery;
    if (saved.move) {
        switch (saved.move->method) {
        case MoveRecord::Method::Rename: recovery = recoverRename(settingsPath, saved, *saved.move); break;
        case MoveRecord::Method::Entries: recovery = recoverEntries(settingsPath, saved, *saved.move); break;
        case MoveRecord::Method::Copy: recovery = recoverCopy(settingsPath, saved, *saved.move, checkpoint); break;
        }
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

ForgetOutcome forgetMove(const QString &settingsPath)
{
    ForgetOutcome outcome;
    // One more try first: a disk that is back finishes the move instead.
    const Recovery tried = recoverInterrupted(settingsPath);
    if (tried.moving) {
        outcome.kind = QStringLiteral("moving");
        outcome.error = QStringLiteral("Tavern is moving its folder right now (%1); try again when it is done").arg(tried.message);
        return outcome;
    }
    outcome.message = tried.pending ? QString() : tried.message;
    QString error;
    const auto lock = SettingsLock::take(settingsPath, &error);
    if (!lock) {
        outcome.kind = QStringLiteral("settings");
        outcome.error = error;
        return outcome;
    }
    const Saved saved = readSaved(settingsPath);
    if (!saved.unreadable.isEmpty()) {
        outcome.kind = QStringLiteral("settings");
        outcome.error = saved.unreadable;
        return outcome;
    }
    outcome.ok = true;
    if (!saved.move)
        return outcome;
    const MoveRecord record = *saved.move;
    outcome.leftBehind = leftBehindOf(record, saved.folder == record.to);
    if (const QString written = finishJournal(settingsPath, record, true); !written.isEmpty()) {
        outcome.ok = false;
        outcome.kind = QStringLiteral("settings");
        outcome.error = written;
        return outcome;
    }
    outcome.forgotten = true;
    return outcome;
}

FolderPresence presenceOf(const QString &folder, const QString &folderId)
{
    FolderPresence presence;
    int error = 0;
    const fs::Fd fd = tree::openFolder(folder, &error);
    if (!fd.valid()) {
        presence.reason = error == ENOENT ? QStringLiteral("%1 is not there").arg(folder)
                        : error == ELOOP  ? QStringLiteral("%1 is a link now, not the Tavern folder").arg(folder)
                                          : QStringLiteral("%1 cannot be opened (%2)").arg(folder, systemText(error));
        return presence;
    }
    if (!folderId.isEmpty()) {
        const MarkerFacts marker = markerOf(fd.get());
        if (!marker.present || marker.id != folderId) {
            presence.reason = marker.present ? QStringLiteral("%1 is another Tavern folder now, not the one chosen").arg(folder)
                                             : QStringLiteral("%1 is not the Tavern folder that was chosen (it has no Tavern marker)").arg(folder);
            return presence;
        }
    }
    presence.present = true;
    return presence;
}

ChoiceOutcome chooseFolder(const QString &settingsPath, const QString &folder, bool acceptWarning,
                           const std::function<void(QStringView)> &checkpoint, const CheckContext &checkContext, bool replace)
{
    ChoiceOutcome outcome;
    const Saved before = readSaved(settingsPath);
    const Layout layout = resolve(Overrides{settingsPath, {}, {}, {}, {}, {}});
    if (layout.source == Source::Moving || layout.source == Source::Unreadable) {
        outcome.kind = layout.source == Source::Moving ? QStringLiteral("moving") : QStringLiteral("settings");
        outcome.error = layout.problem;
        return outcome;
    }
    if (readSaved(settingsPath).move) {
        outcome.kind = QStringLiteral("unfinished-move");
        outcome.error = QStringLiteral("a move of the Tavern folder is not finished; %1").arg(layout.problem);
        return outcome;
    }
    // The chosen folder is missing: only the folder with its id comes
    // back in its place, unless the person asked to start over.
    const bool missing = layout.missing && layout.source == Source::Folder && !layout.derivedFromOldShape;
    if (replace && !missing) {
        outcome.kind = QStringLiteral("already-chosen");
        outcome.folder = absolutePath(folder);
        outcome.error = layout.chosen() ? QStringLiteral("the Tavern folder %1 is there; --replace is only for a Tavern folder that is missing. "
                                                         "Move it with 'tavern folder --move %2' instead")
                                              .arg(shownPath(layout.folder), absolutePath(folder))
                                        : QStringLiteral("no Tavern folder is chosen yet; choose one without --replace");
        return outcome;
    }
    if (missing && !replace) {
        const QString asked = absolutePath(folder);
        outcome.folder = asked;
        const FolderPresence found = presenceOf(asked, before.folderId);
        if (before.folderId.isEmpty() || !found.present) {
            outcome.kind = QStringLiteral("not-the-missing-folder");
            outcome.error = QStringLiteral("%1 is not the Tavern folder that is missing (%2): %3. If that folder is at another place now, give "
                                           "that place; to start over with %1 instead, give --replace (a game that is not in it is downloaded "
                                           "again, and you log in again; %2 stays as it is if it comes back)")
                                .arg(asked, layout.folder,
                                     before.folderId.isEmpty() ? QStringLiteral("the settings do not say which folder was chosen") : found.reason);
            return outcome;
        }
        QString error;
        const auto lock = SettingsLock::take(settingsPath, &error);
        if (!lock) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = error;
            return outcome;
        }
        const Saved now = readSaved(settingsPath);
        if (!now.unreadable.isEmpty() || now.move || now.folder != before.folder || now.folderId != before.folderId) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = QStringLiteral("the settings changed meanwhile; try again");
            return outcome;
        }
        if (const QString written = editSettingsFile(settingsPath, [&asked](QJsonObject &object) { object.insert(QStringLiteral("tavernFolder"), asked); });
            !written.isEmpty()) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = written;
            return outcome;
        }
        hit(checkpoint, u"folder-chosen");
        outcome.ok = true;
        outcome.keptEarlier = true;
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
    // in use, and choosing another would leave the install behind.
    if (layout.source == Source::Folder && layout.folder != check.asked && !replace)
        return alreadyChosen(layout.folder, layout.derivedFromOldShape);
    if (!check.ok() || (check.warning != Finding::None && !acceptWarning)) {
        outcome.kind = kindOfCheck(check);
        outcome.finding = check.ok() ? check.warning : check.refusal;
        outcome.suggestion = check.suggestion;
        outcome.check = check;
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
        // What another Tavern wrote meanwhile wins.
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
        if (!now.folder.isEmpty() && now.folder != check.asked && !(replace && now.folder == before.folder))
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
        // Starting over in the missing folder's own place gives the folder
        // there an id of its own, if it is not that folder.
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
        if (const QString made = makePathDurably(parentPath(record.to)); !made.isEmpty()) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), made);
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
        // On the disk in both parents before the settings name the new place,
        // so after a power cut the settings never name a folder that is not
        // there; else the journal stays and the next start,
        // which finds the folder at its new place, flushes and switches.
        const auto leave = [this](const QString &why) {
            login.release();
            held.lock.reset();
            tidyMovedLock(record.to);
            return refuse(QStringLiteral("io"), QStringLiteral("the folder is at %1 now, but %2; the next start of Tavern finishes the move")
                                                    .arg(record.to, why));
        };
        if (const QString why = syncParents(record.from, record.to); !why.isEmpty())
            return leave(why);
        hit(request.checkpoint, u"move-rename-synced");
        // The settings name the new place; the journal stays until the
        // switch is on the disk and the lock that came along is tidied, so a
        // kill in between is finished by the next start.
        const SettingsWrite switched = editSettingsChecked(request.settingsPath, [this](QJsonObject &object) {
            object.insert(QStringLiteral("tavernFolder"), record.to);
        });
        if (switched.state == SettingsWrite::State::Failed && readSaved(request.settingsPath).folder != record.to) {
            // The next start sees the journal and the folder at its new
            // place, and finishes this.
            login.release();
            held.lock.reset();
            tidyMovedLock(record.to);
            return refuse(QStringLiteral("settings"), switched.error);
        }
        if (!switched.written()) {
            QString again;
            if (!syncSettingsDirectory(request.settingsPath, &again))
                return leave(QStringLiteral("the settings saying so may not be on the disk yet (%1)").arg(switched.error));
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

    // ---- one file system, with entries that are not Tavern's ----------------------------------

    // Tavern's own entries, one rename each, into a staging directory beside
    // the new place, which is then renamed to the new name (foldermove.h).
    // The entries that are not Tavern's are never named in a call.
    MoveOutcome gather(bool targetExists, const struct stat &root)
    {
        if (const QString made = makePathDurably(parentPath(record.to)); !made.isEmpty()) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), made);
        }
        const fs::Fd parent = openParent(record.to);
        if (!parent.valid() || tree::isWithin(parent.get(), folder)) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("inside-current"), QStringLiteral("%1 lies inside the Tavern folder itself; choose a folder outside it").arg(record.to));
        }
        const Identity parentId = tree::identityOf(parent.get());
        record.toParentDevice = parentId.device;
        record.toParentInode = parentId.inode;
        if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty()) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("settings"), written);
        }
        const QString stagingShown = parentPath(record.to) + u'/' + record.staging;
        if (::mkdirat(parent.get(), native(record.staging).constData(), 0700) != 0) {
            const int why = errno;
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), QStringLiteral("cannot create %1: %2").arg(stagingShown, systemText(why)));
        }
        const fs::Fd staging = tree::openChild(parent.get(), record.staging);
        const Identity stagingId = tree::identityOf(staging.get());
        record.stagingDevice = stagingId.device;
        record.stagingInode = stagingId.inode;
        // Puts every entry back and removes what the move made (undoEntries);
        // the journal goes only when that is proven clean.
        const auto rollBack = [&](const QString &kind, const QString &error) {
            const Undone undone = undoEntries(parent.get(), fromFd.get(), record);
            outcome.cancelled = kind == QLatin1String("cancelled");
            QString said = outcome.cancelled ? QStringLiteral("cancelled; everything stays in %1").arg(record.from) : error;
            if (!undone.notes.isEmpty())
                said += QStringLiteral("; ") + undone.notes;
            if (!undone.error.isEmpty()) {
                said += QStringLiteral("; not everything could be put back into %1 (%2): the record of the move is kept, and the next start of "
                                       "Tavern goes on with it")
                            .arg(record.from, undone.error);
                login.release();
                held.lock.reset();
                return refuse(kind, said);
            }
            // The old folder's own times, as they were before the move.
            const struct timespec times[2] = {root.st_atim, root.st_mtim};
            static_cast<void>(::futimens(fromFd.get(), times));
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(kind, said);
        };
        if (!staging.valid())
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot open %1").arg(stagingShown));
        if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty())
            return rollBack(QStringLiteral("settings"), written);
        QString flushed;
        if (!syncDirectoryAt(parent.get(), parentPath(record.to), &flushed))
            return rollBack(QStringLiteral("io"), flushed);
        hit(request.checkpoint, u"move-staged");
        tree::Control looking = control({}, MoveProgress::Stage::Preparing);
        bool first = true;
        for (const QString &name : record.entries) {
            if (looking.stopped())
                return rollBack(QStringLiteral("cancelled"), QStringLiteral("cancelled"));
            const QByteArray raw = native(name);
            if (::renameat2(fromFd.get(), raw.constData(), staging.get(), raw.constData(), RENAME_NOREPLACE) != 0) {
                const int why = errno;
                if (why == ENOENT)
                    continue;
                if (why == EXDEV && first) {
                    // Another mount of the same disk after all: nothing went
                    // yet, so the entries are copied instead.
                    if (const Undone undone = undoEntries(parent.get(), fromFd.get(), record); !undone.error.isEmpty())
                        return rollBack(QStringLiteral("io"), undone.error);
                    record.method = MoveRecord::Method::Copy;
                    record.entries.clear();
                    record.stagingDevice = record.stagingInode = 0;
                    record.toParentDevice = record.toParentInode = 0;
                    outcome.copied = true;
                    if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty()) {
                        static_cast<void>(finishJournal(request.settingsPath, record, false));
                        return refuse(QStringLiteral("settings"), written);
                    }
                    return copy(targetExists);
                }
                return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1/%2 to %3: %4").arg(record.from, name, stagingShown, systemText(why)));
            }
            first = false;
            if (!syncDirectoryAt(fromFd.get(), record.from, &flushed) || !syncDirectoryAt(staging.get(), stagingShown, &flushed))
                return rollBack(QStringLiteral("io"), flushed);
            hit(request.checkpoint, u"move-gathering");
        }
        // The new folder as the old one was: its group, access lists and
        // user attributes, permission bits and times (the entries that went
        // changed the old one's).
        // A group this user is not in cannot be given (chown(2), EPERM): the
        // move goes on, since nothing of Tavern's depends on the group, but
        // the person hears that the new folder's group differs, as people
        // who reached the old folder through its group may not reach it.
        QString groupNote;
        if (struct stat made{}; ::fstat(staging.get(), &made) == 0 && made.st_gid != root.st_gid) {
            const int changed = testing::failGroupChange ? (errno = EPERM, -1) : ::fchown(staging.get(), uid_t(-1), root.st_gid);
            if (changed != 0) {
                const QString why = systemText(errno);
                groupNote = QStringLiteral("%1 has the group %2, not %3 as the old folder had: %4").arg(record.to, groupName(made.st_gid), groupName(root.st_gid), why);
            }
        }
        if (const tree::Outcome carried = tree::copyAttributes(fromFd.get(), staging.get(), stagingShown); !carried.ok())
            return rollBack(QStringLiteral("io"), carried.error);
        const struct timespec times[2] = {root.st_atim, root.st_mtim};
        if (::fchmod(staging.get(), root.st_mode & 07777) != 0 || ::futimens(staging.get(), times) != 0)
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot set the permissions of %1: %2").arg(stagingShown, systemText(errno)));
        if (::fsync(staging.get()) != 0)
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot flush %1: %2").arg(stagingShown, systemText(errno)));
        hit(request.checkpoint, u"move-gathered");
        if (looking.stopped())
            return rollBack(QStringLiteral("cancelled"), QStringLiteral("cancelled"));
        // Placed as a copy is: where nothing is, or in the place of the
        // empty folder that was there, exchanged with it.
        const QByteArray finalName = native(lastName(record.to));
        const Identity target{record.targetDevice, record.targetInode};
        if (targetExists) {
            if (!target.valid() || identityIn(parent.get(), lastName(record.to)) != target)
                return rollBack(QStringLiteral("io"), QStringLiteral("%1 is not the empty folder that was checked; nothing was moved").arg(record.to));
            if (::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_EXCHANGE) != 0) {
                const int why = errno;
                if (why != EINVAL && why != ENOTSUP && why != ENOSYS)
                    return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(why)));
                record.targetDevice = record.targetInode = 0;
                if (const QString journal = writeRecord(request.settingsPath, record); !journal.isEmpty())
                    return rollBack(QStringLiteral("settings"), journal);
                if (::renameat(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData()) != 0)
                    return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(errno)));
            }
            const fs::Fd waiting = record.targetInode != 0 ? tree::openChild(parent.get(), record.staging) : fs::Fd();
            const auto names = waiting.valid() ? fs::namesIn(waiting.get(), stagingShown) : Result<QList<QByteArray>>(QList<QByteArray>{QByteArray("?")});
            if (record.targetInode != 0 && (!names || !names->isEmpty())) {
                static_cast<void>(::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_EXCHANGE));
                return rollBack(QStringLiteral("io"), QStringLiteral("something came into %1 while the move was made; nothing was moved").arg(record.to));
            }
        } else if (::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_NOREPLACE) != 0) {
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(errno)));
        }
        if (!syncDirectoryAt(parent.get(), parentPath(record.to), &flushed))
            return rollBack(QStringLiteral("io"), flushed);
        hit(request.checkpoint, u"move-placed");
        if (identityIn(parent.get(), lastName(record.to)) != stagingId || identityAt(record.to) != stagingId)
            return rollBack(QStringLiteral("io"), QStringLiteral("%1 is not the folder the move made").arg(record.to));

        // The switch, as a copy's.
        const SettingsWrite switched = editSettingsChecked(request.settingsPath, [this](QJsonObject &object) {
            object.insert(QStringLiteral("tavernFolder"), record.to);
        });
        if (switched.state == SettingsWrite::State::Failed) {
            const Saved now = readSaved(request.settingsPath);
            if (!now.unreadable.isEmpty())
                return refuse(QStringLiteral("settings"), QStringLiteral("%1; the settings cannot be read back, so the move waits for the next "
                                                                         "start to decide")
                                                              .arg(switched.error));
            if (now.folder != record.to)
                return rollBack(QStringLiteral("settings"), switched.error);
        }
        outcome.ok = true;
        if (switched.state != SettingsWrite::State::Written) {
            QString again;
            if (!syncSettingsDirectory(request.settingsPath, &again)) {
                outcome.error = QStringLiteral("%1 is the Tavern folder now, but the settings saying so may not be on the disk yet (%2); the next "
                                               "start of Tavern finishes the move")
                                    .arg(record.to, switched.error);
                if (!groupNote.isEmpty())
                    outcome.error = groupNote + QStringLiteral("; ") + outcome.error;
                return outcome;
            }
        }
        hit(request.checkpoint, u"move-switched");
        login.release();
        held.lock.reset();
        progress(MoveProgress::Stage::Removing, 0, 0);
        QString note = groupNote;
        if (const fs::Fd placed = tree::openFolder(record.to); placed.valid() && tree::identityOf(placed.get()) == stagingId) {
            const QString left = finishEntries(parent.get(), fromFd.get(), placed.get(), record);
            note = note.isEmpty() || left.isEmpty() ? note + left : note + QStringLiteral("; ") + left;
            tidyMovedLock(record.to);
            // The side directory, when the lock was all it held.
            ::unlinkat(placed.get(), native(sideName()).constData(), AT_REMOVEDIR);
        }
        if (const auto names = fs::namesIn(fromFd.get(), record.from); names && names->isEmpty())
            removeEmptyRoot(record.from, folder);
        return done(note);
    }

    // ---- across file systems --------------------------------------------------------------

    MoveOutcome copy(bool targetExists)
    {
        record.staging = QStringLiteral(".") + lastName(record.to) + QStringLiteral(".tavern-move-") + record.id;
        if (const QString made = makePathDurably(parentPath(record.to)); !made.isEmpty()) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), made);
        }
        const fs::Fd parent = openParent(record.to);
        if (!parent.valid() || tree::isWithin(parent.get(), folder)) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("inside-current"), QStringLiteral("%1 lies inside the Tavern folder itself; choose a folder outside it").arg(record.to));
        }
        // The parent the staging directory is made in, by identity, with its
        // name: a recovery acts below this very directory only.
        const Identity parentId = tree::identityOf(parent.get());
        record.toParentDevice = parentId.device;
        record.toParentInode = parentId.inode;
        if (const QString written = writeRecord(request.settingsPath, record); !written.isEmpty()) {
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("settings"), written);
        }
        const QString stagingShown = parentPath(record.to) + u'/' + record.staging;
        // The staging directory: made here, exclusively, private from its
        // first moment.
        if (::mkdirat(parent.get(), native(record.staging).constData(), 0700) != 0) {
            const int why = errno;
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(QStringLiteral("io"), QStringLiteral("cannot create %1: %2").arg(stagingShown, systemText(why)));
        }
        const fs::Fd staging = tree::openChild(parent.get(), record.staging);
        const Identity stagingId = tree::identityOf(staging.get());
        record.stagingDevice = stagingId.device;
        record.stagingInode = stagingId.inode;
        bool complete = false;
        // Undoes what this move made in the target's parent (undoCopy); the
        // journal goes only when that is proven clean, else it stays and the
        // result says what waits.
        const auto rollBack = [&](const QString &kind, const QString &error) {
            const Undone undone = undoCopy(parent.get(), record, complete ? &manifest : nullptr);
            outcome.cancelled = kind == QLatin1String("cancelled");
            QString said = outcome.cancelled ? QStringLiteral("cancelled; everything stays in %1").arg(record.from) : error;
            if (!undone.notes.isEmpty())
                said += QStringLiteral("; ") + undone.notes;
            if (!undone.error.isEmpty()) {
                said += QStringLiteral("; what the copy made in %1 could not all be removed (%2): the record of the move is kept, and a start "
                                       "of Tavern that can reach it removes it ('tavern folder --forget-move' leaves it there)")
                            .arg(parentPath(record.to), undone.error);
                login.release();
                held.lock.reset();
                return refuse(kind, said);
            }
            static_cast<void>(finishJournal(request.settingsPath, record, false));
            return refuse(kind, said);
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
            complete = true;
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
        // Placed under its final name: where nothing is, or in the place of
        // the empty folder that was there, which is exchanged with the copy
        // and waits under the staging name, so an undo puts back that very
        // folder.
        const QByteArray finalName = native(lastName(record.to));
        const Identity target{record.targetDevice, record.targetInode};
        if (targetExists) {
            if (!target.valid() || identityIn(parent.get(), lastName(record.to)) != target)
                return rollBack(QStringLiteral("io"), QStringLiteral("%1 is not the empty folder that was checked; nothing was moved").arg(record.to));
            if (::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_EXCHANGE) != 0) {
                const int why = errno;
                if (why != EINVAL && why != ENOTSUP && why != ENOSYS)
                    return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(why)));
                // A file system without the exchange: over the empty folder,
                // which an undo can then only make again.
                record.targetDevice = record.targetInode = 0;
                if (const QString journal = writeRecord(request.settingsPath, record); !journal.isEmpty())
                    return rollBack(QStringLiteral("settings"), journal);
                if (::renameat(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData()) != 0)
                    return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(errno)));
            }
            const fs::Fd waiting = record.targetInode != 0 ? tree::openChild(parent.get(), record.staging) : fs::Fd();
            const auto names = waiting.valid() ? fs::namesIn(waiting.get(), stagingShown) : Result<QList<QByteArray>>(QList<QByteArray>{QByteArray("?")});
            if (record.targetInode != 0 && (!names || !names->isEmpty())) {
                // Something came into it meanwhile: exchanged back.
                static_cast<void>(::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_EXCHANGE));
                return rollBack(QStringLiteral("io"), QStringLiteral("something came into %1 while the copy was made; nothing was moved").arg(record.to));
            }
        } else if (::renameat2(parent.get(), native(record.staging).constData(), parent.get(), finalName.constData(), RENAME_NOREPLACE) != 0) {
            return rollBack(QStringLiteral("io"), QStringLiteral("cannot move %1 to %2: %3").arg(stagingShown, record.to, systemText(errno)));
        }
        QString flushed;
        if (!syncDirectoryAt(parent.get(), parentPath(record.to), &flushed))
            return rollBack(QStringLiteral("io"), flushed);
        hit(request.checkpoint, u"move-placed");
        const auto unplace = [&](const QString &kind, const QString &error) { return rollBack(kind, error); };
        // By its handle and by its path: a parent that is no longer at its
        // path (a disk taken away meanwhile) is not switched to.
        if (identityIn(parent.get(), lastName(record.to)) != stagingId || identityAt(record.to) != stagingId)
            return unplace(QStringLiteral("io"), QStringLiteral("%1 is not the copy that was made").arg(record.to));

        // The switch. A write that did not happen leaves the old folder in
        // use; one whose flush is uncertain leaves the old folder and the
        // journal for the next start.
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
        // The empty folder that was there before goes now.
        QString notes;
        if (record.targetInode != 0 && identityIn(parent.get(), record.staging) == target
            && ::unlinkat(parent.get(), native(record.staging).constData(), AT_REMOVEDIR) != 0)
            notes = QStringLiteral("the empty folder that was at %1 before is kept as %2, as something came into it").arg(record.to, stagingShown);
        progress(MoveProgress::Stage::Removing, 0, 0);
        // The old folder: only what was copied and checked, and only while
        // it is still what was checked; the locks held until it is gone.
        tree::Removed removed = tree::removeVerified(fromFd.get(), record.from, manifest,
                                                     control(QStringLiteral("move-removing"), MoveProgress::Stage::Removing));
        dropForeign(removed);
        tidyOldFolder(fromFd.get(), record.from, folder, held);
        login.release();
        if (!removed.error.isEmpty()) {
            // Not all of it could go: the record stays, so a later start
            // finishes the removal.
            outcome.error = QStringLiteral("%1 is the Tavern folder now; removing the old folder %2 stopped (%3). The record of the move is "
                                           "kept and the next start of Tavern goes on with it")
                                .arg(record.to, record.from, removed.error);
            return outcome;
        }
        QString said = removed.describe(record.from);
        if (!said.isEmpty())
            said += loginNote(removed.changed + removed.added);
        if (!notes.isEmpty())
            said = said.isEmpty() ? notes : said + QStringLiteral("; ") + notes;
        return done(said);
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
                          QStringLiteral("an earlier move of the folder is not finished, so no other move starts: %1").arg(layout.problem));
        int error = 0;
        fromFd = tree::openFolder(from, &error);
        if (!fromFd.valid())
            return error == ELOOP ? refuse(QStringLiteral("not-tavern-folder"), QStringLiteral("%1 is a link now, not the Tavern folder").arg(from))
                                  : refuse(QStringLiteral("io"), QStringLiteral("the Tavern folder %1 is not there").arg(from));
        folder = tree::identityOf(fromFd.get());
        // Before any lock: a settings file inside the folder would wait on
        // its own lock, or move away from under its own path.
        if (settingsInside(request.settingsPath, fromFd.get(), from))
            return refuse(QStringLiteral("settings-inside"),
                          QStringLiteral("the settings file %1 lies inside the Tavern folder %2, so it would move with it; keep the settings "
                                         "outside the folder (the default is %3) and move again")
                              .arg(request.settingsPath, from, defaultSettingsPath()));
        // The folder that was chosen, by its own evidence.
        const Evidence evidence = evidenceOf(fromFd.get());
        const Saved saved = readSaved(request.settingsPath);
        if (!evidence.tavern || (!saved.folderId.isEmpty() && evidence.marker.id != saved.folderId))
            return refuse(QStringLiteral("not-tavern-folder"),
                          QStringLiteral("%1 is not the Tavern folder that was chosen (another folder took its place); nothing was moved").arg(from));
        // The installer's side directory: a real directory of the folder,
        // not a link or a mount point.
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
            outcome.suggestion = check.suggestion;
            return refuse(nameOf(check.refusal), sentenceOf(check.refusal, shownPath(check.asked), shownPath(check.real)));
        }
        // Apart from the folder by identity, not only by the path's text: a
        // bind mount or a link can show the folder at another path.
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
        Identity targetId;
        if (check.exists) {
            const fs::Fd target = tree::openFolder(check.asked);
            const fs::Fd above = openParent(check.asked);
            if (!target.valid() || !above.valid())
                return refuse(QStringLiteral("io"), QStringLiteral("cannot open %1").arg(check.asked));
            if (!fs::sameMount(above.get(), target.get())) {
                outcome.finding = Finding::TargetIsMount;
                return refuse(nameOf(Finding::TargetIsMount), sentenceOf(Finding::TargetIsMount, shownPath(check.asked), shownPath(check.real)));
            }
            sameMount = mountOf(target.get()) == mountOf(fromFd.get());
            targetId = tree::identityOf(target.get());
        }
        // The old folder's parent, by identity, for a recovery that must
        // tell "removed" from "on a disk that is not connected".
        const fs::Fd fromParent = openParent(from);
        if (!fromParent.valid())
            return refuse(QStringLiteral("io"), QStringLiteral("cannot open %1: %2").arg(parentPath(from), systemText(errno)));
        const Identity fromParentId = tree::identityOf(fromParent.get());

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
        // a device or another user's entry in the folder is a refusal.
        tree::ScanOptions options;
        const QString lockEntry = sideName() + QStringLiteral("/") + QLatin1String(lockFileName);
        options.skip = {lockEntry};
        options.ownCopy = {QLatin1String(markerName)};
        options.dropWhenOnlySkipped = {sideName()};
        // The times the move's own lock changed are the copy's as they were.
        options.copyMtimes = {{QStringLiteral("."), qint64(root.st_mtim.tv_sec) * 1000000000 + root.st_mtim.tv_nsec}};
        if (hasSide)
            options.copyMtimes.append({sideName(), qint64(side.st_mtim.tv_sec) * 1000000000 + side.st_mtim.tv_nsec});
        // Only Tavern's own entries are looked at; the others stay where
        // they are, not even opened.
        options.keepAtRoot = [](const QByteArray &name) { return isOwnName(QFile::decodeName(name)); };
        manifest.id = newId();
        if (const tree::Outcome scanned = tree::scanTree(fromFd.get(), from, options, manifest); !scanned.ok())
            return refuse(scanned.kind, scanned.error);
        // What moves and what stays, by the folder's names as they are now.
        const auto names = fs::namesIn(fromFd.get(), from);
        if (!names)
            return refuse(QStringLiteral("io"), names.error().message);
        for (const QByteArray &raw : *names) {
            const QString name = QFile::decodeName(raw);
            if (!isOwnName(name))
                record.kept.append(name);
            else if (name != sideName())
                record.entries.append(name);
        }
        record.kept.sort();
        record.entries.sort();
        // The side directory holds the move's lock: it goes last, so the lock
        // stays where every other Tavern looks for it while the game moves.
        if (hasSide || identityIn(fromFd.get(), sideName()).valid())
            record.entries.append(sideName());
        outcome.kept = record.kept;
        if (request.onKept)
            request.onKept(from, record.kept);

        record.id = manifest.id;
        record.from = from;
        record.to = check.asked;
        record.method = !sameMount ? MoveRecord::Method::Copy : record.kept.isEmpty() ? MoveRecord::Method::Rename : MoveRecord::Method::Entries;
        if (record.method != MoveRecord::Method::Entries)
            record.entries.clear();
        else
            record.staging = QStringLiteral(".") + lastName(record.to) + QStringLiteral(".tavern-move-") + record.id;
        record.createdTarget = !check.exists;
        record.fromDevice = folder.device;
        record.fromInode = folder.inode;
        record.fromParentDevice = fromParentId.device;
        record.fromParentInode = fromParentId.inode;
        record.targetDevice = targetId.device;
        record.targetInode = targetId.inode;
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
        switch (record.method) {
        case MoveRecord::Method::Rename: return rename(check.exists);
        case MoveRecord::Method::Entries: return gather(check.exists, root);
        case MoveRecord::Method::Copy: break;
        }
        return copy(check.exists);
    }
};

} // namespace

MoveOutcome moveFolder(const MoveRequest &request)
{
    Mover mover(request);
    return mover.run();
}

} // namespace tavern::locations
