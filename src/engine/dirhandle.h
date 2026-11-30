// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Directory work through open directory handles, for every place that
// creates, replaces, renames or removes something under a directory the
// user or the network names (the store, the game directory, the side
// directory beside it), so that a link or a mount swapped in under a path
// that was checked cannot send a removal or a write elsewhere.
//
// The rule: a path is resolved once, to a handle on a directory that was
// checked; everything below it is reached relative to that handle, one
// component at a time, never through a symbolic link and never across a
// mount point. So a link planted at any depth (a carried link in a game
// tree, a link where a cache directory should be) can neither redirect a
// write nor make a removal descend into another tree.
//
//   openat2(2) with RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV
//   resolves a relative path below a handle and fails (ELOOP, EXDEV) at the
//   first link or mount point in any component, a bind mount of the same
//   file system included; where the kernel lacks it (ENOSYS, before Linux
//   5.6) the same walk is made with openat(2) and O_NOFOLLOW component by
//   component, comparing mount ids (statx STATX_MNT_ID, or the mount id
//   name_to_handle_at(2) gives), and st_dev only where neither is there.
//   st_dev alone does not see a bind mount: it has its parent's device.
//   Every removal and every directory made below a
//   handle opens its directories this way.
//
// What the walk by hand guarantees is less than openat2: each step is
// opened with O_NOFOLLOW and compared with the mount of the directory it
// was opened from, so no link is followed and no mount point is entered
// (st_dev alone misses a bind mount of the same file system, as said); but
// it is several system calls, so a component renamed between two of them
// is seen as whatever then has its name, still never through a link and
// never outside the handle it started from. Neither walk ever starts from
// a path: a directory swapped in under a name the caller once opened is not
// reached through its handle.
//
// Written from the Linux man pages: openat2(2) for the resolve flags and
// ENOSYS before 5.6 (https://man7.org/linux/man-pages/man2/openat2.2.html),
// open(2) for O_NOFOLLOW, O_DIRECTORY and O_PATH
// (https://man7.org/linux/man-pages/man2/open.2.html), statx(2) for
// STATX_MNT_ID (https://man7.org/linux/man-pages/man2/statx.2.html),
// open_by_handle_at(2) for the mount id of name_to_handle_at
// (https://man7.org/linux/man-pages/man2/open_by_handle_at.2.html) and
// unlinkat(2) (https://man7.org/linux/man-pages/man2/unlinkat.2.html). The
// rule itself is the project's own design; tests/store and tests/install check it with links and the walk
// by hand.
//
// Header only, so that the engine, the installer and the Unity player
// installer share one copy without another entry in the build lists.

#include <QByteArray>
#include <QByteArrayView>
#include <QFile>
#include <QString>
#include <QStringList>

#include <cerrno>
#include <cstring>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "result.h"

namespace tavern::fs {

// An owned file descriptor.
class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) : m_fd(fd) {}
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    Fd(Fd &&other) noexcept : m_fd(std::exchange(other.m_fd, -1)) {}
    Fd &operator=(Fd &&other) noexcept
    {
        if (this != &other) {
            reset();
            m_fd = std::exchange(other.m_fd, -1);
        }
        return *this;
    }
    ~Fd() { reset(); }

    int get() const { return m_fd; }
    bool valid() const { return m_fd >= 0; }
    void reset()
    {
        if (m_fd >= 0)
            ::close(m_fd);
        m_fd = -1;
    }

private:
    int m_fd = -1;
};

inline QString errnoText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

namespace testing {
// For the tests only: skip openat2 and take the walk by hand, as on a kernel
// without it.
inline bool handWalkOnly = false;
// For the tests only: take the mount id from /proc only, as on a kernel
// with neither statx's STATX_MNT_ID nor name_to_handle_at's mount id.
inline bool procMountIdOnly = false;
} // namespace testing

inline Error ioError(const QString &what, int error)
{
    return makeError(ErrorKind::Io, QStringLiteral("%1: %2").arg(what, errnoText(error)));
}

// Why a resolution below a handle stopped, in words for the user.
inline Error refusedPath(const QString &where, int error)
{
    if (error == ELOOP)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("%1 goes through a symbolic link; Tavern does not write or delete through links").arg(where));
    if (error == EXDEV)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("%1 crosses a mount point; Tavern does not write or delete across file systems there").arg(where));
    if (error == ENOTDIR)
        return makeError(ErrorKind::Io, QStringLiteral("%1: something that is not a directory stands in the path").arg(where));
    return ioError(where, error);
}

// A name that can be one component: not empty, not "." or "..", no slash.
inline bool isComponent(const QByteArray &name)
{
    return !name.isEmpty() && name != "." && name != ".." && !name.contains('/') && !name.contains('\0');
}

// The components of a relative path ("a/b/c"); empty components (from a
// doubled slash) are skipped; nullopt-like empty list plus `ok` false for
// "." or ".." or an absolute path.
inline QList<QByteArray> componentsOf(const QString &relative, bool &ok)
{
    ok = true;
    QList<QByteArray> parts;
    if (relative.startsWith(u'/')) {
        ok = false;
        return parts;
    }
    for (const QByteArray &part : QFile::encodeName(relative).split('/')) {
        if (part.isEmpty())
            continue;
        if (!isComponent(part)) {
            ok = false;
            return {};
        }
        parts.append(part);
    }
    return parts;
}

// Opens the directory the user named (the store root, a game directory's
// parent), following links in it: the user's choice. With `noFollow` the
// last component must not be a link itself.
inline Result<Fd> openDirectory(const QString &path, bool noFollow = false)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | (noFollow ? O_NOFOLLOW : 0));
    if (fd < 0) {
        const int error = errno;
        if (noFollow && error == ELOOP)
            return refusedPath(path, error);
        return ioError(QStringLiteral("cannot open the directory %1").arg(path), error);
    }
    return Fd(fd);
}

// The id of the mount `fd` is on, for the walk by hand: statx's
// STATX_MNT_ID (Linux 5.8), else the mount id name_to_handle_at(2) reports
// (Linux 2.6.39; also where the file system has no file handles, which then
// fails with EOPNOTSUPP but still sets it on the kernels that know it, so
// only a value it changed is used), else the mnt_id of /proc/self/fdinfo
// (proc(5), Linux 3.15). False when none gives one.
inline bool kernelMountIdOf(int fd, quint64 &id)
{
    struct statx extended{};
    if (::statx(fd, "", AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW, STATX_MNT_ID, &extended) == 0 && (extended.stx_mask & STATX_MNT_ID)) {
        id = extended.stx_mnt_id;
        return true;
    }
    // MAX_HANDLE_SZ (128) bytes after the header.
    alignas(struct file_handle) unsigned char buffer[sizeof(struct file_handle) + 128] = {};
    auto *handle = reinterpret_cast<struct file_handle *>(buffer);
    handle->handle_bytes = 128;
    int mount = -1;
    const int got = ::name_to_handle_at(fd, "", handle, &mount, AT_EMPTY_PATH);
    if ((got == 0 || errno == EOPNOTSUPP || errno == EOVERFLOW) && mount >= 0) {
        id = quint64(mount);
        return true;
    }
    return false;
}

// The "mnt_id:" line of /proc/self/fdinfo/<fd> (Linux 3.15): so st_dev, blind to a bind mount of the same file system, is left
// only where /proc is not there either.
inline bool procMountIdOf(int fd, quint64 &id)
{
    const QByteArray name = "/proc/self/fdinfo/" + QByteArray::number(fd);
    const int info = ::open(name.constData(), O_RDONLY | O_CLOEXEC);
    if (info < 0)
        return false;
    char text[1024];
    const ssize_t length = ::read(info, text, sizeof text - 1);
    ::close(info);
    if (length <= 0)
        return false;
    for (const QByteArray &line : QByteArray(text, length).split('\n'))
        if (line.startsWith("mnt_id:")) {
            bool ok = false;
            id = line.mid(7).trimmed().toULongLong(&ok);
            return ok;
        }
    return false;
}

inline bool mountIdOf(int fd, quint64 &id)
{
    return (!testing::procMountIdOnly && kernelMountIdOf(fd, id)) || procMountIdOf(fd, id);
}

// Whether `inner` (opened below `outer`) is on the same mount: the mount
// ids when the kernel gives them, else the devices.
inline bool sameMount(int outer, int inner)
{
    quint64 outerId = 0;
    quint64 innerId = 0;
    if (mountIdOf(outer, outerId) && mountIdOf(inner, innerId))
        return outerId == innerId;
    struct stat a{};
    struct stat b{};
    return ::fstat(outer, &a) == 0 && ::fstat(inner, &b) == 0 && a.st_dev == b.st_dev;
}

// openat2 below `dir`, refusing links and mount points in every component
// (and in the last one too: O_NOFOLLOW semantics for it as well). Returns
// the descriptor or -1 with errno set.
inline int openBeneath(int dir, const QByteArray &relative, int flags, mode_t mode = 0)
{
#ifdef SYS_openat2
    if (!testing::handWalkOnly) {
    open_how how{};
    how.flags = quint64(flags | O_CLOEXEC | O_NOFOLLOW);
    how.mode = (flags & (O_CREAT | O_TMPFILE)) ? mode : 0;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV;
    const long fd = ::syscall(SYS_openat2, dir, relative.constData(), &how, sizeof how);
    if (fd >= 0 || errno != ENOSYS)
        return int(fd);
    }
#endif
    // The same walk by hand.
    bool ok = false;
    const QList<QByteArray> parts = componentsOf(QFile::decodeName(relative), ok);
    if (!ok || parts.isEmpty()) {
        errno = ok ? ENOENT : EXDEV;
        return -1;
    }
    int current = ::fcntl(dir, F_DUPFD_CLOEXEC, 0);
    if (current < 0)
        return -1;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const bool last = i + 1 == parts.size();
        const int next = ::openat(current, parts.at(i).constData(),
                                  last ? (flags | O_CLOEXEC | O_NOFOLLOW) : (O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW), mode);
        const int error = errno;
        if (next < 0) {
            ::close(current);
            errno = error;
            return -1;
        }
        // Compared with the directory it was opened from: every step stays
        // on the mount `dir` is on.
        const bool same = sameMount(current, next);
        ::close(current);
        if (!same) {
            ::close(next);
            errno = EXDEV;
            return -1;
        }
        current = next;
    }
    return current;
}

// The directory at `relative` below `root` (empty: `root` itself, as a new
// descriptor), which must be a real directory reached without links or
// mount points.
inline Result<Fd> openDirectoryBeneath(int root, const QString &relative, const QString &where)
{
    bool ok = false;
    const QList<QByteArray> parts = componentsOf(relative, ok);
    if (!ok)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not a relative path").arg(where));
    if (parts.isEmpty()) {
        const int fd = ::fcntl(root, F_DUPFD_CLOEXEC, 0);
        if (fd < 0)
            return ioError(where, errno);
        return Fd(fd);
    }
    const int fd = openBeneath(root, parts.join('/'), O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return refusedPath(where, errno);
    return Fd(fd);
}

// Creates the missing directories of `relative` below `root`, one
// component at a time (mode `mode` for the ones it makes), and returns the
// last one. A link, a file or a mount point (a bind mount of the same file
// system too) in the way is an error; nothing is created through it.
inline Result<Fd> makeDirectoriesBeneath(int root, const QString &relative, const QString &where, mode_t mode = 0755)
{
    bool ok = false;
    const QList<QByteArray> parts = componentsOf(relative, ok);
    if (!ok)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not a relative path").arg(where));
    Fd current(::fcntl(root, F_DUPFD_CLOEXEC, 0));
    if (!current.valid())
        return ioError(where, errno);
    for (const QByteArray &part : parts) {
        // openBeneath: no link, and no mount point (a bind mount of the
        // same file system too) is gone through or made into.
        int next = openBeneath(current.get(), part, O_RDONLY | O_DIRECTORY);
        if (next < 0 && errno == ENOENT) {
            if (::mkdirat(current.get(), part.constData(), mode) != 0 && errno != EEXIST)
                return ioError(QStringLiteral("cannot create a directory of %1").arg(where), errno);
            next = openBeneath(current.get(), part, O_RDONLY | O_DIRECTORY);
        }
        if (next < 0)
            return refusedPath(where, errno);
        Fd opened(next);
        current = std::move(opened);
    }
    return current;
}

// lstat of `name` in `dir`; false when it is not there (errno set).
inline bool statAt(int dir, const QByteArray &name, struct stat &status)
{
    return ::fstatat(dir, name.constData(), &status, AT_SYMLINK_NOFOLLOW) == 0;
}

// The names in a directory, without "." and "..".
inline Result<QList<QByteArray>> namesIn(int dir, const QString &where)
{
    const int copy = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (copy < 0)
        return ioError(QStringLiteral("cannot read the directory %1").arg(where), errno);
    DIR *handle = ::fdopendir(copy);
    if (handle == nullptr) {
        const int error = errno;
        ::close(copy);
        return ioError(QStringLiteral("cannot read the directory %1").arg(where), error);
    }
    QList<QByteArray> names;
    errno = 0;
    while (const dirent *entry = ::readdir(handle)) {
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0)
            continue;
        names.append(QByteArray(entry->d_name));
        errno = 0;
    }
    const int error = errno;
    ::closedir(handle);
    if (error != 0)
        return ioError(QStringLiteral("cannot read the directory %1").arg(where), error);
    return names;
}

// Removes `name` from `dir`: a file or a link as itself, a directory with
// everything in it, never following a link and never descending into a
// mount point (another file system or a bind mount of the same one: an
// error, and nothing below it is touched). An absent name is fine.
inline Status removeAt(int dir, const QByteArray &name, const QString &where)
{
    if (!isComponent(name))
        return makeError(ErrorKind::Malformed, QStringLiteral("%1: '%2' is not a name").arg(where, QFile::decodeName(name)));
    struct stat status{};
    if (!statAt(dir, name, status))
        return errno == ENOENT ? Status{} : ioError(QStringLiteral("cannot inspect %1").arg(where), errno);
    if (!S_ISDIR(status.st_mode)) {
        if (::unlinkat(dir, name.constData(), 0) != 0 && errno != ENOENT)
            return ioError(QStringLiteral("cannot delete %1").arg(where), errno);
        return {};
    }
    // openBeneath refuses a mount point, a bind mount of the same file
    // system (whose st_dev is its parent's) included: nothing below one is
    // ever removed.
    Fd inner(openBeneath(dir, name, O_RDONLY | O_DIRECTORY));
    if (!inner.valid())
        return refusedPath(where, errno);
    struct stat opened{};
    if (::fstat(inner.get(), &opened) != 0 || opened.st_ino != status.st_ino || opened.st_dev != status.st_dev)
        return makeError(ErrorKind::Io, QStringLiteral("%1 changed while it was being deleted").arg(where));
    const auto names = namesIn(inner.get(), where);
    if (!names)
        return names.error();
    for (const QByteArray &child : *names)
        if (const Status removed = removeAt(inner.get(), child, where + u'/' + QFile::decodeName(child)); !removed)
            return removed;
    if (::unlinkat(dir, name.constData(), AT_REMOVEDIR) != 0 && errno != ENOENT)
        return ioError(QStringLiteral("cannot delete the directory %1").arg(where), errno);
    return {};
}

// Removes `relative` (a path below `root`) as removeAt does, its parent
// opened beneath `root` (openBeneath: no link and no mount point on the
// way). An absent path, or an absent parent, is fine.
inline Status removeBeneath(int root, const QString &relative, const QString &where)
{
    bool ok = false;
    const QList<QByteArray> parts = componentsOf(relative, ok);
    if (!ok || parts.isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not a relative path below its tree").arg(where));
    const QByteArray name = parts.last();
    if (parts.size() == 1)
        return removeAt(root, name, where);
    const Fd parent(openBeneath(root, parts.mid(0, parts.size() - 1).join('/'), O_RDONLY | O_DIRECTORY));
    if (!parent.valid())
        return errno == ENOENT ? Status{} : Status(refusedPath(where, errno));
    return removeAt(parent.get(), name, where);
}

// Everything inside `dir` (the directory itself stays).
inline Status removeContentsAt(int dir, const QString &where)
{
    const auto names = namesIn(dir, where);
    if (!names)
        return names.error();
    for (const QByteArray &child : *names)
        if (const Status removed = removeAt(dir, child, where + u'/' + QFile::decodeName(child)); !removed)
            return removed;
    return {};
}

// fsync of a directory handle.
inline Status syncHandle(int dir, const QString &where)
{
    if (::fsync(dir) != 0)
        return ioError(QStringLiteral("cannot flush the directory %1").arg(where), errno);
    return {};
}

// The last component of a relative path and the path of its parent.
inline std::pair<QString, QByteArray> splitLast(const QString &relative)
{
    const qsizetype slash = relative.lastIndexOf(u'/');
    if (slash < 0)
        return {QString(), QFile::encodeName(relative)};
    return {relative.left(slash), QFile::encodeName(relative.mid(slash + 1))};
}

// lstat of `relative` below `root`, every component reached as openBeneath
// reaches it (a link as the last component is described as itself, since
// O_PATH with O_NOFOLLOW opens the link: openat2(2)). False with errno set
// when it cannot be reached that way.
inline bool statBeneath(int root, const QByteArray &relative, struct stat &status)
{
    if (root < 0) {
        errno = EBADF;
        return false;
    }
    const Fd opened(openBeneath(root, relative, O_PATH));
    if (!opened.valid())
        return false;
    return ::fstat(opened.get(), &status) == 0;
}

// Writes `bytes` as the new file `name` in `dir` with exactly `mode`: under
// "<name>.tavern-part" (made new, O_EXCL and O_NOFOLLOW, so nothing planted
// there is written through), flushed, then renamed over whatever has the
// name, a link included (rename(2) replaces the link itself); then the
// directory is flushed unless `syncDirectory` is false.
inline Status writeAtomicallyAt(int dir, const QByteArray &name, QByteArrayView bytes, mode_t mode, const QString &where,
                                bool syncDirectory = true)
{
    if (!isComponent(name))
        return makeError(ErrorKind::Malformed, QStringLiteral("%1: '%2' is not a name").arg(where, QFile::decodeName(name)));
    const QByteArray part = name + ".tavern-part";
    ::unlinkat(dir, part.constData(), 0);
    Fd fd(::openat(dir, part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!fd.valid())
        return ioError(QStringLiteral("cannot create %1").arg(where), errno);
    const auto fail = [&](const QString &what, int error) {
        ::unlinkat(dir, part.constData(), 0);
        return ioError(what.arg(where), error);
    };
    if (::fchmod(fd.get(), mode) != 0)
        return fail(QStringLiteral("cannot set the mode of %1"), errno);
    qsizetype done = 0;
    while (done < bytes.size()) {
        const ssize_t wrote = ::write(fd.get(), bytes.data() + done, std::size_t(bytes.size() - done));
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote < 0)
            return fail(QStringLiteral("cannot write %1"), errno);
        done += wrote;
    }
    if (::fsync(fd.get()) != 0)
        return fail(QStringLiteral("cannot flush %1"), errno);
    fd.reset();
    if (::renameat(dir, part.constData(), dir, name.constData()) != 0)
        return fail(QStringLiteral("cannot write %1"), errno);
    return syncDirectory ? syncHandle(dir, where) : Status{};
}

// A path that leads to the directory open at `fd` itself, for a function of
// another module that only reads through a path: /proc/self/fd/<fd> is a
// link the kernel resolves to the open file, not to whatever has its name
// now (proc(5), /proc/pid/fd/), and the rest of a path below it is resolved
// from there. Used for reading only; every write goes through the handle.
// Where /proc is not mounted, or does not lead to that directory, it is
// `fallback`, the directory's own name, resolved as any path is.
inline QString pinnedPath(int fd, const QString &fallback)
{
    const QByteArray path = "/proc/self/fd/" + QByteArray::number(fd);
    struct stat viaProc{};
    struct stat held{};
    if (::stat(path.constData(), &viaProc) == 0 && ::fstat(fd, &held) == 0 && viaProc.st_dev == held.st_dev && viaProc.st_ino == held.st_ino)
        return QString::fromLatin1(path);
    return fallback;
}

// A message of such a reader as the user should read it: the pinned path
// replaced by the directory's own name.
inline QString shownAs(QString message, const QString &pinned, const QString &shown)
{
    if (pinned != shown)
        message.replace(pinned, shown);
    return message;
}

} // namespace tavern::fs
