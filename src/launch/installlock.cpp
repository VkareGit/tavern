// SPDX-License-Identifier: GPL-3.0-or-later
// flock(2) on <parent>/.<name>.tavern/lock; see installlock.h.

#include "installlock.h"

#include "dirhandle.h"
#include "processref.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::launch {

namespace {

constexpr qint64 maxRecordBytes = 64 * 1024;
// A try is lost only when another Tavern removed or replaced the lock file
// or its directory at that very moment. Each further try waits a little
// longer (about half a second in all), so several Taverns taking and
// releasing the lock in a tight loop cannot wear the tries out.
constexpr int acquireAttempts = 64;
constexpr useconds_t acquireBackoffStepMicroseconds = 250;

QString errnoText()
{
    return QString::fromLocal8Bit(std::strerror(errno));
}

std::optional<LockPurpose> purposeFromName(const QString &name)
{
    for (const LockPurpose purpose : {LockPurpose::Install, LockPurpose::Repair, LockPurpose::Play, LockPurpose::SelfTest})
        if (nameOf(purpose) == name)
            return purpose;
    return std::nullopt;
}

QByteArray readAllFrom(int fd)
{
    QByteArray bytes;
    char buffer[4096];
    off_t offset = 0;
    while (bytes.size() < maxRecordBytes) {
        const ssize_t got = ::pread(fd, buffer, sizeof buffer, offset);
        if (got <= 0)
            break;
        bytes.append(buffer, got);
        offset += got;
    }
    return bytes;
}

std::optional<LockHolder> parseRecord(const QByteArray &bytes)
{
    if (bytes.trimmed().isEmpty())
        return std::nullopt;
    const QJsonObject root = QJsonDocument::fromJson(bytes).object();
    const auto purpose = purposeFromName(root.value(QLatin1String("purpose")).toString());
    const qint64 pid = root.value(QLatin1String("pid")).toInteger();
    if (!purpose || pid <= 0)
        return std::nullopt;
    LockHolder holder;
    holder.purpose = *purpose;
    holder.pid = pid;
    holder.command = root.value(QLatin1String("command")).toString();
    holder.since = root.value(QLatin1String("since")).toString();
    holder.gamePid = root.value(QLatin1String("gamePid")).toInteger();
    holder.gameStart = root.value(QLatin1String("gameStart")).toString();
    return holder;
}

QByteArray recordOf(const LockHolder &holder)
{
    QJsonObject root{{QStringLiteral("pid"), holder.pid},
                     {QStringLiteral("purpose"), nameOf(holder.purpose)},
                     {QStringLiteral("command"), holder.command},
                     {QStringLiteral("since"), holder.since}};
    if (holder.gamePid > 0) {
        root.insert(QStringLiteral("gamePid"), holder.gamePid);
        root.insert(QStringLiteral("gameStart"), holder.gameStart);
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact) + '\n';
}

// The game a dead Tavern left running, if it still runs.
bool gameStillRunning(const LockHolder &holder)
{
    if (holder.gamePid <= 0)
        return false;
    if (::kill(pid_t(holder.gamePid), 0) != 0 && errno != EPERM)
        return false;
    // Ended, though nobody collected it (its Tavern is gone, and what took
    // the orphan over does not collect): the game no longer runs.
    if (processIsZombie(holder.gamePid))
        return false;
    const QString start = processStartTime(holder.gamePid);
    return holder.gameStart.isEmpty() || start.isEmpty() || start == holder.gameStart;
}

QString describe(const LockHolder &holder)
{
    QString text = QStringLiteral("%1 (pid %2").arg(holder.command.isEmpty() ? QStringLiteral("another Tavern") : holder.command).arg(holder.pid);
    if (!holder.since.isEmpty())
        text += QStringLiteral(", since %1").arg(holder.since);
    if (holder.gamePid > 0)
        text += QStringLiteral(", game pid %1").arg(holder.gamePid);
    return text + u')';
}

} // namespace

QString nameOf(LockPurpose purpose)
{
    switch (purpose) {
    case LockPurpose::Install: return QStringLiteral("install");
    case LockPurpose::Repair: return QStringLiteral("repair");
    case LockPurpose::Play: return QStringLiteral("play");
    case LockPurpose::SelfTest: return QStringLiteral("selftest");
    }
    return QStringLiteral("unknown");
}

QString sideDirectoryOf(const QString &gameDir)
{
    if (gameDir.isEmpty())
        return {};
    const QString game = QDir::cleanPath(QDir(gameDir).absolutePath());
    const QFileInfo info(game);
    if (info.fileName().isEmpty() || game == QLatin1String("/"))
        return {};
    return info.absolutePath() + QLatin1String("/.") + info.fileName() + QLatin1String(".tavern");
}

QString lockPathOf(const QString &gameDir)
{
    const QString side = sideDirectoryOf(gameDir);
    return side.isEmpty() ? QString() : side + QLatin1String("/lock");
}

LaunchFailure lockRefusal(const QString &gameDir, const std::optional<LockHolder> &holder)
{
    if (!holder)
        return makeLaunchFailure(LaunchError::InstallRunning,
                                 QStringLiteral("%1 is locked by another Tavern process (%2)").arg(gameDir, lockPathOf(gameDir)));
    switch (holder->purpose) {
    case LockPurpose::Play:
        return makeLaunchFailure(LaunchError::GameRunning,
                                 QStringLiteral("the game is running from %1, started by %2").arg(gameDir, describe(*holder)));
    case LockPurpose::SelfTest:
        return makeLaunchFailure(LaunchError::SelfTestRunning,
                                 QStringLiteral("a self-test is running the game from %1: %2").arg(gameDir, describe(*holder)));
    case LockPurpose::Install:
        return makeLaunchFailure(LaunchError::InstallRunning, QStringLiteral("%1 is being installed by %2").arg(gameDir, describe(*holder)));
    case LockPurpose::Repair:
        return makeLaunchFailure(LaunchError::InstallRunning, QStringLiteral("%1 is being verified and repaired by %2").arg(gameDir, describe(*holder)));
    }
    return makeLaunchFailure(LaunchError::InstallRunning, QStringLiteral("%1 is locked").arg(gameDir));
}

namespace {

// The side directory, made when missing, opened beneath the game
// directory's parent with links and mount points refused: the lock never follows a link or a mount at .<name>.tavern into
// another directory. ENOENT from the side directory itself (removed by a
// releasing holder between the two calls) is for the caller to retry.
struct SideHandles {
    fs::Fd parent;
    fs::Fd side;
};

LaunchResult<SideHandles> openSide(const QString &gameDir, const QString &side, const QByteArray &sideName, bool &retry)
{
    retry = false;
    const QString parentPath = QFileInfo(side).absolutePath();
    SideHandles handles;
    handles.parent = fs::Fd(::open(QFile::encodeName(parentPath).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!handles.parent.valid()) {
        if (errno == ENOENT)
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot lock %1: the directory that holds it is not there").arg(gameDir));
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot open %1: %2").arg(parentPath, errnoText()));
    }
    // Only the side directory itself is made, never a directory above it:
    // a folder moved or deleted meanwhile is not brought back empty by
    // taking its lock.
    if (::mkdirat(handles.parent.get(), sideName.constData(), 0755) != 0 && errno != EEXIST)
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot create %1: %2").arg(side, errnoText()));
    handles.side = fs::Fd(fs::openBeneath(handles.parent.get(), sideName, O_RDONLY | O_DIRECTORY));
    if (!handles.side.valid()) {
        if (errno == ENOENT) {
            retry = true;
            return makeLaunchFailure(LaunchError::FileError, QString());
        }
        const Error refused = fs::refusedPath(side, errno);
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot lock %1: %2; it is left as it is").arg(gameDir, refused.message),
                                 QStringLiteral("Make %1 a real directory of its own, or move it away.").arg(side));
    }
    return handles;
}

bool sameEntry(const struct stat &a, const struct stat &b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

// Whether the side directory held through `side` was removed, or replaced
// at its name, since it was opened: a releasing holder does that at any
// moment. A file cannot be made in a removed directory, and file systems
// say so differently: btrfs, tmpfs and overlayfs on them hand out the
// unnamed file and refuse the link (ENOENT); ext4 refuses the unnamed file
// itself with EPERM ("Cannot create files in a deleted directory",
// __ext4_new_inode in fs/ext4/ialloc.c; measured on Linux 7.2 with ext4
// and in the archlinux container of the check workflow). Either way the
// acquire starts again with a fresh side directory.
bool sideDirectoryGone(int parent, int side, const QByteArray &sideName)
{
    struct stat held{}, named{};
    if (::fstat(side, &held) != 0 || held.st_nlink == 0)
        return true;
    return ::fstatat(parent, sideName.constData(), &named, AT_SYMLINK_NOFOLLOW) != 0 || !sameEntry(held, named);
}

// A new lock file born with its record and already locked (an existing file
// without a record is never Tavern's): written as an
// unnamed file (O_TMPFILE) and given the name "lock" only if the name is
// free. -1 with `exists` when another file has the name now; -1 with
// `unsupported` when the file system has no unnamed files (the caller then
// creates the name with O_EXCL and writes the record at once).
int createLockFile(int side, const QByteArray &record, bool &exists, bool &unsupported)
{
    exists = false;
    unsupported = false;
    const int fd = ::openat(side, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) {
        unsupported = errno == EOPNOTSUPP || errno == EISDIR || errno == EINVAL;
        return -1;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0 || ::pwrite(fd, record.constData(), std::size_t(record.size()), 0) != record.size()) {
        const int error = errno;
        ::close(fd);
        errno = error;
        return -1;
    }
    const QByteArray self = "/proc/self/fd/" + QByteArray::number(fd);
    if (::linkat(AT_FDCWD, self.constData(), side, "lock", AT_SYMLINK_FOLLOW) != 0) {
        const int error = errno;
        ::close(fd);
        exists = error == EEXIST;
        // No /proc to name the file through.
        unsupported = error == ENOENT && ::access("/proc/self/fd", F_OK) != 0;
        errno = error;
        return -1;
    }
    return fd;
}

} // namespace

LaunchResult<InstallLock> InstallLock::acquire(const QString &gameDir, LockPurpose purpose, const QString &command)
{
    const QString side = sideDirectoryOf(gameDir);
    if (side.isEmpty())
        return makeLaunchFailure(LaunchError::InvalidSetting, QStringLiteral("'%1' cannot be a game directory").arg(gameDir));
    const QString game = QDir::cleanPath(QDir(gameDir).absolutePath());
    const QString path = side + QLatin1String("/lock");
    const QByteArray sideName = QFile::encodeName(QFileInfo(side).fileName());
    LockHolder holder;
    holder.purpose = purpose;
    holder.pid = qint64(::getpid());
    holder.command = command;
    holder.since = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    for (int attempt = 0; attempt < acquireAttempts; ++attempt) {
        if (attempt > 0)
            ::usleep(useconds_t(attempt) * acquireBackoffStepMicroseconds);
        bool retry = false;
        auto handles = openSide(gameDir, side, sideName, retry);
        if (!handles) {
            if (retry)
                continue; // the side directory went away under us; make it again
            return handles.failure();
        }
        const int sideFd = handles.value().side.get();
        bool fresh = false;
        int fd = ::openat(sideFd, "lock", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0 && errno == ENOENT) {
            bool exists = false, unsupported = false;
            fd = createLockFile(sideFd, recordOf(holder), exists, unsupported);
            if (fd < 0 && unsupported) {
                // No unnamed files here: the name with O_EXCL and the record
                // at once (a Tavern killed in between leaves an empty file,
                // which holds nothing to lose and is taken over).
                fd = ::openat(sideFd, "lock", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
                if (fd >= 0) {
                    const QByteArray record = recordOf(holder);
                    if (::flock(fd, LOCK_EX | LOCK_NB) != 0 || ::pwrite(fd, record.constData(), std::size_t(record.size()), 0) != record.size()) {
                        ::unlinkat(sideFd, "lock", 0);
                        ::close(fd);
                        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot write %1: %2").arg(path, errnoText()));
                    }
                } else {
                    exists = errno == EEXIST;
                }
            }
            if (fd < 0) {
                const int error = errno;
                if (exists || error == ENOENT || sideDirectoryGone(handles.value().parent.get(), sideFd, sideName))
                    continue; // made by another meanwhile, or the directory went
                errno = error;
                return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot create %1: %2").arg(path, errnoText()));
            }
            fresh = true;
        } else if (fd < 0) {
            if (errno == ENOENT)
                continue;
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot open %1: %2").arg(path, errnoText()));
        }
        // Only a regular file of this user can be a lock this Tavern wrote;
        // anything else is left as it is.
        struct stat opened{};
        if (::fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode) || opened.st_uid != ::geteuid()) {
            ::close(fd);
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("%1 is not a lock file Tavern made; it is left as it is").arg(path),
                                     QStringLiteral("Move it out of %1 and try again.").arg(side));
        }
        if (!fresh && ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const int error = errno;
            const auto current = parseRecord(readAllFrom(fd));
            ::close(fd);
            if (error == EWOULDBLOCK)
                return lockRefusal(game, current);
            errno = error;
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot lock %1: %2").arg(path, errnoText()));
        }
        // Still the file at the name, in the directory at the side
        // directory's name? A holder that released it unlinked both.
        struct stat locked{}, named{}, sideHeld{}, sideNamed{};
        if (::fstat(fd, &locked) != 0 || ::fstatat(sideFd, "lock", &named, AT_SYMLINK_NOFOLLOW) != 0 || !sameEntry(locked, named)
            || ::fstat(sideFd, &sideHeld) != 0 || ::fstatat(handles.value().parent.get(), sideName.constData(), &sideNamed, AT_SYMLINK_NOFOLLOW) != 0
            || !sameEntry(sideHeld, sideNamed)) {
            ::close(fd);
            continue;
        }
        std::optional<LockHolder> previous;
        if (!fresh) {
            // Ownership before any change: the file holds a record a Tavern wrote, or nothing at
            // all (an earlier Tavern killed between creating and writing
            // it: there is nothing in it to lose). Other bytes, whitespace
            // too, are someone's own file under this name; it is neither
            // truncated nor removed.
            const QByteArray bytes = readAllFrom(fd);
            previous = parseRecord(bytes);
            if (!previous && !bytes.isEmpty()) {
                ::close(fd);
                return makeLaunchFailure(LaunchError::FileError,
                                         QStringLiteral("%1 is not a lock record Tavern wrote; it is left as it is").arg(path),
                                         QStringLiteral("Move it out of %1 and try again.").arg(side));
            }
            if (previous && gameStillRunning(*previous)) {
                // The Tavern that started it is gone; the game is not. The
                // record stays as it is.
                ::close(fd);
                return lockRefusal(game, previous);
            }
        }
        InstallLock lock;
        lock.m_fd = fd;
        lock.m_path = path;
        lock.m_side = side;
        lock.m_sideName = sideName;
        lock.m_tookOver = previous;
        lock.m_holder = holder;
        // The lock keeps its own copies of the handles, for the release.
        lock.m_parentFd = ::fcntl(handles.value().parent.get(), F_DUPFD_CLOEXEC, 0);
        lock.m_sideFd = ::fcntl(sideFd, F_DUPFD_CLOEXEC, 0);
        if (!fresh)
            if (auto written = lock.writeRecord(); !written)
                return written.failure();
        return lock;
    }
    return makeLaunchFailure(LaunchError::FileError, QStringLiteral("%1 kept changing while Tavern tried to lock it").arg(path));
}

InstallLock::InstallLock(InstallLock &&other) noexcept
    : m_fd(std::exchange(other.m_fd, -1)), m_parentFd(std::exchange(other.m_parentFd, -1)), m_sideFd(std::exchange(other.m_sideFd, -1)),
      m_path(std::move(other.m_path)), m_side(std::move(other.m_side)), m_sideName(std::move(other.m_sideName)),
      m_holder(std::move(other.m_holder)), m_tookOver(std::move(other.m_tookOver))
{
}

InstallLock &InstallLock::operator=(InstallLock &&other) noexcept
{
    if (this != &other) {
        release();
        m_fd = std::exchange(other.m_fd, -1);
        m_parentFd = std::exchange(other.m_parentFd, -1);
        m_sideFd = std::exchange(other.m_sideFd, -1);
        m_path = std::move(other.m_path);
        m_side = std::move(other.m_side);
        m_sideName = std::move(other.m_sideName);
        m_holder = std::move(other.m_holder);
        m_tookOver = std::move(other.m_tookOver);
    }
    return *this;
}

InstallLock::~InstallLock()
{
    release();
}

LaunchStatus InstallLock::writeRecord()
{
    const QByteArray record = recordOf(m_holder);
    if (::ftruncate(m_fd, 0) != 0 || ::pwrite(m_fd, record.constData(), std::size_t(record.size()), 0) != record.size())
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot write %1: %2").arg(m_path, errnoText()));
    return {};
}

LaunchStatus InstallLock::setGameProcess(qint64 pid)
{
    if (m_fd < 0)
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("the lock is not held"));
    m_holder.gamePid = pid;
    m_holder.gameStart = processStartTime(pid);
    return writeRecord();
}

void InstallLock::closeHandles()
{
    for (int *fd : {&m_fd, &m_sideFd, &m_parentFd}) {
        if (*fd >= 0)
            ::close(*fd);
        *fd = -1;
    }
}

void InstallLock::release()
{
    if (m_fd < 0)
        return;
    // Only the file this lock holds, through the handles it was taken
    // with: an entry that took the name since stays,
    // and a side directory that took the side directory's name too.
    struct stat held{}, named{}, side{}, sideNamed{};
    if (::fstat(m_fd, &held) == 0 && ::fstatat(m_sideFd, "lock", &named, AT_SYMLINK_NOFOLLOW) == 0 && sameEntry(held, named))
        ::unlinkat(m_sideFd, "lock", 0);
    ::close(m_fd);
    m_fd = -1;
    // Only when empty: the installer's staged tree and cache live there too.
    if (::fstat(m_sideFd, &side) == 0 && ::fstatat(m_parentFd, m_sideName.constData(), &sideNamed, AT_SYMLINK_NOFOLLOW) == 0
        && sameEntry(side, sideNamed))
        ::unlinkat(m_parentFd, m_sideName.constData(), AT_REMOVEDIR);
    closeHandles();
}

void InstallLock::leaveForGame()
{
    if (m_fd < 0)
        return;
    closeHandles();
}

std::optional<LockHolder> currentLockHolder(const QString &gameDir)
{
    const QString side = sideDirectoryOf(gameDir);
    if (side.isEmpty())
        return std::nullopt;
    // Read the way acquire reaches it: no link, no mount at the side
    // directory.
    const fs::Fd parent(::open(QFile::encodeName(QFileInfo(side).absolutePath()).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    const int fd = parent.valid() ? fs::openBeneath(parent.get(), QFile::encodeName(QFileInfo(side).fileName()) + "/lock", O_RDONLY) : -1;
    if (fd < 0)
        return std::nullopt;
    const auto holder = parseRecord(readAllFrom(fd));
    const bool held = ::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(fd);
    if (held)
        return holder ? holder : std::optional<LockHolder>(LockHolder{});
    if (holder && gameStillRunning(*holder))
        return holder;
    return std::nullopt;
}

} // namespace tavern::launch
