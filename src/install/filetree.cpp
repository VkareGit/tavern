// SPDX-License-Identifier: GPL-3.0-or-later
#include "filetree.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <thread>

#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dirhandle.h"

namespace tavern::install {

namespace {

QString errnoText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

Error ioError(const QString &what, int error)
{
    return makeError(ErrorKind::Io, QStringLiteral("%1: %2").arg(what, errnoText(error)));
}

QByteArray native(const QString &path)
{
    return QFile::encodeName(path);
}

QString partName(const QString &path)
{
    return path + QLatin1String(".tavern-part");
}

bool writeAll(int fd, const char *data, qsizetype size)
{
    while (size > 0) {
        const ssize_t done = ::write(fd, data, static_cast<std::size_t>(size));
        if (done < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        data += done;
        size -= done;
    }
    return true;
}

// Creates "<path>.tavern-part" fresh (an old one from a crash is replaced).
Result<int> openPart(const QString &path, mode_t mode)
{
    const QByteArray part = native(partName(path));
    ::unlink(part.constData());
    const int fd = ::open(part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return ioError(QStringLiteral("cannot create %1").arg(partName(path)), errno);
    if (::fchmod(fd, mode) != 0) {
        const int error = errno;
        ::close(fd);
        ::unlink(part.constData());
        return ioError(QStringLiteral("cannot set the mode of %1").arg(partName(path)), error);
    }
    return fd;
}

// fsync, close and rename the part over `path`; on failure the part goes.
Status finishPart(int fd, const QString &path)
{
    const QByteArray part = native(partName(path));
    if (::fsync(fd) != 0) {
        const int error = errno;
        ::close(fd);
        ::unlink(part.constData());
        return ioError(QStringLiteral("cannot flush %1").arg(partName(path)), error);
    }
    ::close(fd);
    if (::rename(part.constData(), native(path).constData()) != 0) {
        const int error = errno;
        ::unlink(part.constData());
        return ioError(QStringLiteral("cannot rename %1 into place").arg(path), error);
    }
    return {};
}

void appendDigest(Md5 &key, const QByteArray &digest)
{
    for (std::size_t i = 0; i < key.size() && qsizetype(i) < digest.size(); ++i)
        key[i] = static_cast<quint8>(digest.at(qsizetype(i)));
}

Status listInto(const QString &root, const QString &relative, std::vector<TreeEntry> &entries)
{
    const QString directory = relative.isEmpty() ? root : root + u'/' + relative;
    DIR *handle = ::opendir(native(directory).constData());
    if (handle == nullptr)
        return ioError(QStringLiteral("cannot read the directory %1").arg(directory), errno);
    QStringList names;
    errno = 0;
    while (const dirent *entry = ::readdir(handle)) {
        const char *name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
            continue;
        names.append(QFile::decodeName(name));
    }
    const int error = errno;
    ::closedir(handle);
    if (error != 0)
        return ioError(QStringLiteral("cannot read the directory %1").arg(directory), error);
    names.sort();
    for (const QString &name : std::as_const(names)) {
        const QString path = relative.isEmpty() ? name : relative + u'/' + name;
        const FileStat stat = statPath(root + u'/' + path);
        entries.push_back(TreeEntry{path, stat});
        if (stat.directory)
            if (const Status inner = listInto(root, path, entries); !inner)
                return inner;
    }
    return {};
}

FileStat fileStatOf(const struct stat &status)
{
    FileStat result;
    result.exists = true;
    result.regular = S_ISREG(status.st_mode);
    result.directory = S_ISDIR(status.st_mode);
    result.symlink = S_ISLNK(status.st_mode);
    result.size = quint64(status.st_size);
    result.mtimeNs = qint64(status.st_mtim.tv_sec) * 1'000'000'000 + qint64(status.st_mtim.tv_nsec);
    result.mode = quint32(status.st_mode) & 07777;
    result.inode = quint64(status.st_ino);
    result.device = quint64(status.st_dev);
    result.links = quint64(status.st_nlink);
    return result;
}

// The MD5 of what `fd` reads from its current offset to the end.
Result<Md5> md5OfDescriptor(int fd, const QString &where, const std::atomic<bool> *stop, std::atomic<quint64> *read)
{
    QCryptographicHash md5(QCryptographicHash::Md5);
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    for (;;) {
        if (stop != nullptr && stop->load(std::memory_order_relaxed))
            return makeError(ErrorKind::Io, QStringLiteral("cancelled"));
        const ssize_t got = ::read(fd, buffer.data(), std::size_t(buffer.size()));
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return ioError(QStringLiteral("cannot read %1").arg(where), errno);
        }
        if (got == 0)
            break;
        md5.addData(QByteArrayView(buffer.constData(), got));
        if (read != nullptr)
            read->fetch_add(quint64(got), std::memory_order_relaxed);
    }
    Md5 key{};
    appendDigest(key, md5.result());
    return key;
}

// The bytes of `in` into `out` (a reflink where it can, unless `hash`), with
// their MD5 when `hash` is set.
Result<std::optional<Md5>> copyDescriptor(int in, int out, bool hash, const QString &fromWhere, const QString &toWhere)
{
    std::optional<Md5> digest;
    // A reflink shares the extents: no byte is read or written.
    if (hash || ::ioctl(out, FICLONE, in) != 0) {
        QCryptographicHash md5(QCryptographicHash::Md5);
        QByteArray buffer(1 << 20, Qt::Uninitialized);
        for (;;) {
            const ssize_t got = ::read(in, buffer.data(), std::size_t(buffer.size()));
            if (got < 0) {
                if (errno == EINTR)
                    continue;
                return ioError(QStringLiteral("cannot read %1").arg(fromWhere), errno);
            }
            if (got == 0)
                break;
            if (hash)
                md5.addData(QByteArrayView(buffer.constData(), got));
            if (!writeAll(out, buffer.constData(), got))
                return ioError(QStringLiteral("cannot write %1").arg(toWhere), errno);
        }
        if (hash) {
            Md5 key{};
            appendDigest(key, md5.result());
            digest = key;
        }
    }
    return digest;
}

// md5OfFiles with each file opened by `open` (a descriptor, or -1 with
// errno set).
Result<std::vector<std::optional<Md5>>> hashMany(qsizetype count, const std::function<int(qsizetype)> &open,
                                                 const std::function<QString(qsizetype)> &where, const CancelToken *cancel, int threads,
                                                 const HashReporting &reporting)
{
    std::vector<std::optional<Md5>> results(static_cast<std::size_t>(count));
    if (count == 0)
        return results;
    if (threads <= 0)
        threads = int(std::clamp<unsigned>(std::thread::hardware_concurrency(), 1, 8));
    threads = int(std::min<qsizetype>(threads, count));
    std::atomic<bool> stop{false};
    std::atomic<qsizetype> next{0};
    std::atomic<int> running{threads};
    // Progress: the hashing threads only count, the calling thread reports.
    std::atomic<qint64> filesDone{0};
    std::atomic<quint64> bytesRead{0};
    const CancelSubscription subscription(cancel, [&stop] { stop.store(true); });
    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t)
        workers.emplace_back([&] {
            for (;;) {
                const qsizetype i = next.fetch_add(1);
                if (i >= count || stop.load())
                    break;
                const fs::Fd fd(open(i));
                if (fd.valid())
                    if (const auto md5 = md5OfDescriptor(fd.get(), where(i), &stop, &bytesRead); md5)
                        results[std::size_t(i)] = *md5;
                filesDone.fetch_add(1, std::memory_order_relaxed);
            }
            running.fetch_sub(1);
        });
    const auto report = [&] {
        reporting.onProgress(HashProgress{filesDone.load(std::memory_order_relaxed), bytesRead.load(std::memory_order_relaxed)});
    };
    QElapsedTimer sinceReport;
    sinceReport.start();
    if (reporting.onProgress)
        report();
    // The event loop keeps turning, so a Ctrl+C notifier can fire.
    while (running.load() > 0) {
        if (QCoreApplication::instance() != nullptr)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (reporting.onProgress && !stop.load() && sinceReport.elapsed() >= reporting.intervalMs) {
            sinceReport.restart();
            report();
        }
    }
    for (std::thread &worker : workers)
        worker.join();
    if (isCancelled(cancel))
        return makeError(ErrorKind::Io, QStringLiteral("cancelled"));
    if (reporting.onProgress)
        report();
    return results;
}

Status listAt(int directory, const QString &relative, const QString &where, std::vector<TreeEntry> &entries)
{
    const QString here = relative.isEmpty() ? where : where + u'/' + relative;
    const auto names = fs::namesIn(directory, here);
    if (!names)
        return names.error();
    QStringList sorted;
    for (const QByteArray &name : *names)
        sorted.append(QFile::decodeName(name));
    sorted.sort();
    for (const QString &name : std::as_const(sorted)) {
        const QString path = relative.isEmpty() ? name : relative + u'/' + name;
        const QByteArray native = QFile::encodeName(name);
        struct stat status{};
        const FileStat stat = fs::statAt(directory, native, status) ? fileStatOf(status) : FileStat{};
        entries.push_back(TreeEntry{path, stat});
        if (!stat.directory)
            continue;
        const fs::Fd inner(fs::openBeneath(directory, native, O_RDONLY | O_DIRECTORY));
        if (!inner.valid()) {
            // A mount point is listed and not entered (its callers refuse
            // it); one that went meanwhile is simply gone.
            if (errno == EXDEV || errno == ENOENT)
                continue;
            return fs::refusedPath(where + u'/' + path, errno);
        }
        if (const Status listed = listAt(inner.get(), path, where, entries); !listed)
            return listed;
    }
    return {};
}

Status syncAt(int directory, const QString &where)
{
    const auto names = fs::namesIn(directory, where);
    if (!names)
        return names.error();
    for (const QByteArray &name : *names) {
        struct stat status{};
        if (!fs::statAt(directory, name, status) || !S_ISDIR(status.st_mode))
            continue;
        const fs::Fd inner(fs::openBeneath(directory, name, O_RDONLY | O_DIRECTORY));
        if (!inner.valid()) {
            if (errno == EXDEV || errno == ENOENT)
                continue;
            return fs::refusedPath(where + u'/' + QFile::decodeName(name), errno);
        }
        if (const Status synced = syncAt(inner.get(), where + u'/' + QFile::decodeName(name)); !synced)
            return synced;
    }
    return fs::syncHandle(directory, where);
}

} // namespace

FileStat statPath(const QString &path)
{
    struct stat status{};
    if (::lstat(native(path).constData(), &status) != 0)
        return {};
    return fileStatOf(status);
}

Status makeDirectories(const QString &path)
{
    const FileStat stat = statPath(path);
    if (stat.directory)
        return {};
    if (stat.exists)
        return makeError(ErrorKind::Io, QStringLiteral("%1 is in the way of a directory").arg(path));
    if (!QDir().mkpath(path))
        return makeError(ErrorKind::Io, QStringLiteral("cannot create the directory %1").arg(path));
    return {};
}

Status syncDirectory(const QString &path)
{
    const int fd = ::open(native(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return ioError(QStringLiteral("cannot open the directory %1").arg(path), errno);
    const int synced = ::fsync(fd);
    const int error = errno;
    ::close(fd);
    if (synced != 0)
        return ioError(QStringLiteral("cannot flush the directory %1").arg(path), error);
    return {};
}

Status syncFileSystem(const QString &path)
{
    const int fd = ::open(native(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return ioError(QStringLiteral("cannot open %1").arg(path), errno);
    const int synced = ::syncfs(fd);
    const int error = errno;
    ::close(fd);
    if (synced != 0)
        return ioError(QStringLiteral("cannot flush the file system of %1").arg(path), error);
    return {};
}

Status syncTree(const QString &root)
{
    auto entries = listTree(root);
    if (!entries)
        return entries.error();
    for (auto it = entries->rbegin(); it != entries->rend(); ++it)
        if (it->stat.directory)
            if (const Status synced = syncDirectory(root + u'/' + it->path); !synced)
                return synced;
    return syncDirectory(root);
}

Status writeFileAtomically(const QString &path, QByteArrayView bytes, mode_t mode)
{
    const auto fd = openPart(path, mode);
    if (!fd)
        return fd.error();
    if (!writeAll(*fd, bytes.data(), bytes.size())) {
        const int error = errno;
        ::close(*fd);
        ::unlink(native(partName(path)).constData());
        return ioError(QStringLiteral("cannot write %1").arg(partName(path)), error);
    }
    if (const Status finished = finishPart(*fd, path); !finished)
        return finished;
    return syncDirectory(QFileInfo(path).absolutePath());
}

Result<std::optional<Md5>> copyFile(const QString &from, const QString &to, mode_t mode, bool hash)
{
    const int in = ::open(native(from).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (in < 0)
        return ioError(QStringLiteral("cannot read %1").arg(from), errno);
    const auto out = openPart(to, mode);
    if (!out) {
        ::close(in);
        return out.error();
    }
    const auto digest = copyDescriptor(in, *out, hash, from, partName(to));
    ::close(in);
    if (!digest) {
        ::close(*out);
        ::unlink(native(partName(to)).constData());
        return digest.error();
    }
    if (const Status finished = finishPart(*out, to); !finished)
        return finished.error();
    return *digest;
}

Status linkFile(const QString &from, const QString &to)
{
    if (::link(native(from).constData(), native(to).constData()) != 0)
        return ioError(QStringLiteral("cannot link %1 to %2").arg(from, to), errno);
    return {};
}

Status moveFile(const QString &from, const QString &to, mode_t mode)
{
    if (::rename(native(from).constData(), native(to).constData()) == 0) {
        if (::chmod(native(to).constData(), mode) != 0)
            return ioError(QStringLiteral("cannot set the mode of %1").arg(to), errno);
        return {};
    }
    if (errno != EXDEV)
        return ioError(QStringLiteral("cannot move %1 to %2").arg(from, to), errno);
    const auto copied = copyFile(from, to, mode);
    if (!copied)
        return copied.error();
    if (::unlink(native(from).constData()) != 0)
        return ioError(QStringLiteral("cannot delete %1 after copying it").arg(from), errno);
    return {};
}

Status exchangeDirectories(const QString &a, const QString &b)
{
    if (::renameat2(AT_FDCWD, native(a).constData(), AT_FDCWD, native(b).constData(), RENAME_EXCHANGE) == 0)
        return {};
    const int error = errno;
    if (error == EINVAL || error == ENOSYS || error == EOPNOTSUPP)
        return makeError(ErrorKind::Unsupported, QStringLiteral("the file system of %1 cannot exchange two directories: %2")
                                                     .arg(a, errnoText(error)));
    return ioError(QStringLiteral("cannot exchange %1 and %2").arg(a, b), error);
}

Status renameNoReplace(const QString &from, const QString &to)
{
    if (::renameat2(AT_FDCWD, native(from).constData(), AT_FDCWD, native(to).constData(), RENAME_NOREPLACE) == 0)
        return {};
    if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP)
        return ioError(QStringLiteral("cannot rename %1 to %2").arg(from, to), errno);
    // No RENAME_NOREPLACE here: check, then rename (only Tavern, holding
    // its lock, creates these names).
    if (statPath(to).exists)
        return makeError(ErrorKind::Io, QStringLiteral("cannot rename %1 to %2: it exists").arg(from, to));
    if (::rename(native(from).constData(), native(to).constData()) != 0)
        return ioError(QStringLiteral("cannot rename %1 to %2").arg(from, to), errno);
    return {};
}

Status removeTree(const QString &path)
{
    const FileStat stat = statPath(path);
    if (!stat.exists)
        return {};
    // Through a handle on the parent: nothing below is reached through a
    // link, and a mount point inside the tree stops the removal before
    // anything on it is touched (dirhandle.h).
    const QFileInfo info(QDir::cleanPath(path));
    auto parent = fs::openDirectory(info.absolutePath());
    if (!parent)
        return parent.error();
    return fs::removeAt(parent->get(), QFile::encodeName(info.fileName()), path);
}

Status removeTree(const QString &root, const QString &relative)
{
    auto top = fs::openDirectory(root);
    if (!top)
        return top.error();
    return fs::removeBeneath(top->get(), relative, root + u'/' + relative);
}

Result<Md5> md5OfFile(const QString &path, const std::atomic<bool> *stop, std::atomic<quint64> *read)
{
    const fs::Fd fd(::open(native(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!fd.valid())
        return ioError(QStringLiteral("cannot read %1").arg(path), errno);
    return md5OfDescriptor(fd.get(), path, stop, read);
}

Result<std::vector<std::optional<Md5>>> md5OfFiles(const QStringList &paths, const CancelToken *cancel, int threads,
                                                   const HashReporting &reporting)
{
    return hashMany(
        paths.size(), [&paths](qsizetype i) { return ::open(native(paths.at(i)).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW); },
        [&paths](qsizetype i) { return paths.at(i); }, cancel, threads, reporting);
}

Result<std::vector<TreeEntry>> listTree(const QString &root)
{
    std::vector<TreeEntry> entries;
    if (const Status listed = listInto(root, {}, entries); !listed)
        return listed.error();
    return entries;
}

FileStat statBeneath(int root, const QString &relative)
{
    struct stat status{};
    if (!fs::statBeneath(root, QFile::encodeName(relative), status))
        return {};
    return fileStatOf(status);
}

Result<std::vector<TreeEntry>> listTreeAt(int root, const QString &where)
{
    std::vector<TreeEntry> entries;
    if (const Status listed = listAt(root, {}, where, entries); !listed)
        return listed.error();
    return entries;
}

Status syncTreeAt(int root, const QString &where)
{
    return syncAt(root, where);
}

Result<std::optional<Md5>> copyFileAt(int fromRoot, const QString &from, int toDirectory, const QByteArray &toName, mode_t mode,
                                      const QString &fromWhere, const QString &toWhere, bool hash)
{
    if (!fs::isComponent(toName))
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not a name").arg(toWhere));
    const fs::Fd in(fs::openBeneath(fromRoot, QFile::encodeName(from), O_RDONLY));
    if (!in.valid())
        return fs::refusedPath(QStringLiteral("cannot read %1").arg(fromWhere), errno);
    const QByteArray part = toName + ".tavern-part";
    const QString partWhere = partName(toWhere);
    ::unlinkat(toDirectory, part.constData(), 0);
    fs::Fd out(::openat(toDirectory, part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!out.valid())
        return ioError(QStringLiteral("cannot create %1").arg(partWhere), errno);
    const auto fail = [&](const Error &error) -> Result<std::optional<Md5>> {
        ::unlinkat(toDirectory, part.constData(), 0);
        return error;
    };
    if (::fchmod(out.get(), mode) != 0)
        return fail(ioError(QStringLiteral("cannot set the mode of %1").arg(partWhere), errno));
    const auto digest = copyDescriptor(in.get(), out.get(), hash, fromWhere, partWhere);
    if (!digest)
        return fail(digest.error());
    if (::fsync(out.get()) != 0)
        return fail(ioError(QStringLiteral("cannot flush %1").arg(partWhere), errno));
    out.reset();
    if (::renameat(toDirectory, part.constData(), toDirectory, toName.constData()) != 0)
        return fail(ioError(QStringLiteral("cannot rename %1 into place").arg(toWhere), errno));
    return *digest;
}

Result<Md5> md5OfFileAt(int root, const QString &relative, const QString &where)
{
    const fs::Fd fd(fs::openBeneath(root, QFile::encodeName(relative), O_RDONLY));
    if (!fd.valid())
        return fs::refusedPath(QStringLiteral("cannot read %1").arg(where), errno);
    return md5OfDescriptor(fd.get(), where, nullptr, nullptr);
}

Result<std::vector<std::optional<Md5>>> md5OfFilesAt(int root, const QStringList &relative, const CancelToken *cancel, int threads,
                                                     const HashReporting &reporting)
{
    return hashMany(
        relative.size(), [root, &relative](qsizetype i) { return fs::openBeneath(root, QFile::encodeName(relative.at(i)), O_RDONLY); },
        [&relative](qsizetype i) { return relative.at(i); }, cancel, threads, reporting);
}

} // namespace tavern::install
