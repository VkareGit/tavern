// SPDX-License-Identifier: GPL-3.0-or-later
// flock(2) on <parent>/.<name>.tavern/lock; see installlock.h.

#include "installlock.h"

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

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::launch {

namespace {

constexpr qint64 maxRecordBytes = 64 * 1024;
constexpr int acquireAttempts = 8;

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

LaunchResult<InstallLock> InstallLock::acquire(const QString &gameDir, LockPurpose purpose, const QString &command)
{
    const QString side = sideDirectoryOf(gameDir);
    if (side.isEmpty())
        return makeLaunchFailure(LaunchError::InvalidSetting, QStringLiteral("'%1' cannot be a game directory").arg(gameDir));
    const QString game = QDir::cleanPath(QDir(gameDir).absolutePath());
    const QString path = side + QLatin1String("/lock");
    const QByteArray encoded = QFile::encodeName(path);
    const QByteArray sideName = QFile::encodeName(side);
    for (int attempt = 0; attempt < acquireAttempts; ++attempt) {
        // Only the side directory itself is made, never a directory above
        // it: a folder moved or deleted meanwhile is not brought back empty
        // by taking its lock.
        if (::mkdir(sideName.constData(), 0755) != 0 && errno != EEXIST) {
            if (errno == ENOENT)
                return makeLaunchFailure(LaunchError::FileError,
                                         QStringLiteral("cannot lock %1: the directory that holds it is not there").arg(gameDir));
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot create %1: %2").arg(side, errnoText()));
        }
        const int fd = ::open(encoded.constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd < 0) {
            if (errno == ENOENT)
                continue; // the side directory went away under us; make it again
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot open %1: %2").arg(path, errnoText()));
        }
        // Only a regular file of this user can be a lock this Tavern wrote
        // (second review R4); anything else is left as it is.
        struct stat opened{};
        if (::fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode) || opened.st_uid != ::geteuid()) {
            ::close(fd);
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("%1 is not a lock file Tavern made; it is left as it is").arg(path),
                                     QStringLiteral("Move it out of %1 and try again.").arg(side));
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const int error = errno;
            const auto holder = parseRecord(readAllFrom(fd));
            ::close(fd);
            if (error == EWOULDBLOCK)
                return lockRefusal(game, holder);
            errno = error;
            return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot lock %1: %2").arg(path, errnoText()));
        }
        // Still the file at the path? A holder that released it unlinked it.
        struct stat locked{}, named{};
        if (::fstat(fd, &locked) != 0 || ::lstat(encoded.constData(), &named) != 0 || locked.st_ino != named.st_ino
            || locked.st_dev != named.st_dev) {
            ::close(fd);
            continue;
        }
        // Ownership before any change (second review R4): the file is new
        // or empty (a Tavern killed between creating and writing it), or it
        // holds a record a Tavern wrote. Other bytes are someone's own file
        // under this name; it is neither truncated nor removed.
        const QByteArray bytes = readAllFrom(fd);
        const auto previous = parseRecord(bytes);
        if (!previous && !bytes.trimmed().isEmpty()) {
            ::close(fd);
            return makeLaunchFailure(LaunchError::FileError,
                                     QStringLiteral("%1 is not a lock record Tavern wrote; it is left as it is").arg(path),
                                     QStringLiteral("Move it out of %1 and try again.").arg(side));
        }
        if (previous && gameStillRunning(*previous)) {
            // The Tavern that started it is gone; the game is not. The record
            // stays as it is.
            ::close(fd);
            return lockRefusal(game, previous);
        }
        InstallLock lock;
        lock.m_fd = fd;
        lock.m_path = path;
        lock.m_side = side;
        lock.m_tookOver = previous;
        lock.m_holder.purpose = purpose;
        lock.m_holder.pid = qint64(::getpid());
        lock.m_holder.command = command;
        lock.m_holder.since = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        if (auto written = lock.writeRecord(); !written)
            return written.failure();
        return lock;
    }
    return makeLaunchFailure(LaunchError::FileError, QStringLiteral("%1 kept changing while Tavern tried to lock it").arg(path));
}

InstallLock::InstallLock(InstallLock &&other) noexcept
    : m_fd(other.m_fd), m_path(std::move(other.m_path)), m_side(std::move(other.m_side)), m_holder(std::move(other.m_holder)),
      m_tookOver(std::move(other.m_tookOver))
{
    other.m_fd = -1;
}

InstallLock &InstallLock::operator=(InstallLock &&other) noexcept
{
    if (this != &other) {
        release();
        m_fd = other.m_fd;
        m_path = std::move(other.m_path);
        m_side = std::move(other.m_side);
        m_holder = std::move(other.m_holder);
        m_tookOver = std::move(other.m_tookOver);
        other.m_fd = -1;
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

void InstallLock::release()
{
    if (m_fd < 0)
        return;
    // Only the file this lock holds: an entry that took the name since
    // (second review R4) stays.
    const QByteArray path = QFile::encodeName(m_path);
    struct stat held{}, named{};
    if (::fstat(m_fd, &held) == 0 && ::lstat(path.constData(), &named) == 0 && held.st_dev == named.st_dev && held.st_ino == named.st_ino)
        ::unlink(path.constData());
    ::close(m_fd);
    m_fd = -1;
    // Only when empty: the installer's staged tree and cache live there too.
    ::rmdir(QFile::encodeName(m_side).constData());
}

void InstallLock::leaveForGame()
{
    if (m_fd < 0)
        return;
    ::close(m_fd);
    m_fd = -1;
}

std::optional<LockHolder> currentLockHolder(const QString &gameDir)
{
    const QString path = lockPathOf(gameDir);
    if (path.isEmpty())
        return std::nullopt;
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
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
