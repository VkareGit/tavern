// SPDX-License-Identifier: GPL-3.0-or-later
#include "treecopy.h"

#include "canceltoken.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cerrno>
#include <map>
#include <set>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace tavern::locations::tree {

namespace {

constexpr qsizetype chunkBytes = 1 << 20;

qint64 nanoseconds(const struct timespec &time)
{
    return qint64(time.tv_sec) * 1000000000 + qint64(time.tv_nsec);
}

struct timespec timespecOf(qint64 ns)
{
    struct timespec time{};
    time.tv_sec = time_t(ns / 1000000000);
    time.tv_nsec = long(ns % 1000000000);
    return time;
}

QString join(const QString &root, const QByteArray &relative)
{
    return relative == "." ? root : root + u'/' + shownName(relative);
}

QByteArray parentOf(const QByteArray &relative)
{
    const qsizetype slash = relative.lastIndexOf('/');
    return slash < 0 ? QByteArray() : relative.left(slash);
}

QByteArray nameOf(const QByteArray &relative)
{
    return relative.mid(relative.lastIndexOf('/') + 1);
}

QByteArray childOf(const QByteArray &relative, const QByteArray &name)
{
    return relative == "." || relative.isEmpty() ? name : relative + '/' + name;
}

bool validUtf8(const QByteArray &bytes)
{
    return QString::fromUtf8(bytes).toUtf8() == bytes;
}

QList<QByteArray> bytesOf(const QStringList &names)
{
    QList<QByteArray> list;
    for (const QString &name : names)
        list.append(QFile::encodeName(name));
    return list;
}

Outcome failure(const QString &kind, const QString &error)
{
    return Outcome{error, kind};
}

Outcome ioFailure(const QString &what, int error)
{
    return failure(QStringLiteral("io"), QStringLiteral("%1: %2").arg(what, fs::errnoText(error)));
}

// The directory `relative` below `root` (the root itself for "" or "."),
// opened without links and mount points.
fs::Fd openDirectoryAt(int root, const QByteArray &relative, int *error)
{
    if (relative.isEmpty() || relative == ".") {
        const int fd = ::fcntl(root, F_DUPFD_CLOEXEC, 0);
        if (fd < 0 && error)
            *error = errno;
        return fs::Fd(fd);
    }
    const int fd = fs::openBeneath(root, relative, O_RDONLY | O_DIRECTORY);
    if (fd < 0 && error)
        *error = errno;
    return fs::Fd(fd);
}

bool sameTimes(const struct stat &status, const Entry &entry)
{
    return nanoseconds(status.st_mtim) == entry.mtimeNs;
}

Kind kindOf(const struct stat &status)
{
    return S_ISDIR(status.st_mode) ? Kind::Directory : S_ISLNK(status.st_mode) ? Kind::Link : Kind::File;
}

QByteArray linkTextAt(int dir, const QByteArray &name)
{
    QByteArray text(4096, Qt::Uninitialized);
    const ssize_t length = ::readlinkat(dir, name.constData(), text.data(), std::size_t(text.size()));
    if (length < 0 || length >= text.size())
        return {};
    text.truncate(qsizetype(length));
    return text;
}

// The extended attributes a copy carries: the POSIX ACLs and the user's
// own ("user."). Others (security labels, the file system's own) belong to
// the system and are not the user's to copy.
bool carried(const QByteArray &name)
{
    return name.startsWith("user.") || name == "system.posix_acl_access" || name == "system.posix_acl_default";
}

// name -> value of every carried attribute of an open file or directory.
bool attributesOf(int fd, std::map<QByteArray, QByteArray> &into, int *error)
{
    into.clear();
    QByteArray names(4096, Qt::Uninitialized);
    ssize_t length = ::flistxattr(fd, names.data(), std::size_t(names.size()));
    if (length < 0 && errno == ERANGE) {
        names.resize(65536);
        length = ::flistxattr(fd, names.data(), std::size_t(names.size()));
    }
    if (length < 0) {
        if (errno == ENOTSUP)
            return true;
        *error = errno;
        return false;
    }
    names.truncate(qsizetype(length));
    for (const QByteArray &name : names.split('\0')) {
        if (name.isEmpty() || !carried(name))
            continue;
        QByteArray value(65536, Qt::Uninitialized);
        const ssize_t size = ::fgetxattr(fd, name.constData(), value.data(), std::size_t(value.size()));
        if (size < 0) {
            if (errno == ENODATA)
                continue;
            *error = errno;
            return false;
        }
        value.truncate(qsizetype(size));
        into[name] = value;
    }
    return true;
}

// The source's group, permission bits, carried attributes and times on the
// copy (an open file or directory). fchown first: it clears set-id bits.
Outcome applyMetadata(int sourceFd, int targetFd, const Entry &entry, const QString &shown)
{
    struct stat target{};
    if (::fstat(targetFd, &target) != 0)
        return ioFailure(QStringLiteral("cannot inspect %1").arg(shown), errno);
    if (target.st_gid != entry.gid && ::fchown(targetFd, uid_t(-1), gid_t(entry.gid)) != 0)
        return ioFailure(QStringLiteral("cannot give %1 the group it has now").arg(shown), errno);
    if (Outcome copied = copyAttributes(sourceFd, targetFd, shown); !copied.ok())
        return copied;
    // The bits last: an ACL written above sets the group bits from its
    // mask, which the source's bits already show.
    if (::fchmod(targetFd, mode_t(entry.mode)) != 0)
        return ioFailure(QStringLiteral("cannot give %1 its permissions").arg(shown), errno);
    const struct timespec times[2] = {timespecOf(entry.atimeNs), timespecOf(entry.copyMtimeNs >= 0 ? entry.copyMtimeNs : entry.mtimeNs)};
    if (::futimens(targetFd, times) != 0)
        return ioFailure(QStringLiteral("cannot give %1 its times").arg(shown), errno);
    return {};
}

} // namespace

Outcome copyAttributes(int source, int target, const QString &targetShown)
{
    std::map<QByteArray, QByteArray> attributes, inherited;
    int error = 0;
    if (!attributesOf(source, attributes, &error))
        return ioFailure(QStringLiteral("cannot read the access lists of %1").arg(targetShown), error);
    // What the copy got on its own (a default ACL of the directory it was
    // made in) and the source does not have goes: access is the source's.
    if (!attributesOf(target, inherited, &error))
        return ioFailure(QStringLiteral("cannot read the access lists of %1").arg(targetShown), error);
    for (const auto &[name, value] : inherited)
        if (attributes.find(name) == attributes.end() && ::fremovexattr(target, name.constData()) != 0 && errno != ENODATA)
            return ioFailure(QStringLiteral("cannot remove the %2 %1 got where it was made").arg(targetShown, QString::fromLatin1(name)), errno);
    for (const auto &[name, value] : attributes)
        if (::fsetxattr(target, name.constData(), value.constData(), std::size_t(value.size()), 0) != 0)
            return ioFailure(QStringLiteral("the disk of %1 cannot keep its %2").arg(targetShown, QString::fromLatin1(name)), errno);
    return {};
}

QString shownName(const QByteArray &path)
{
    if (validUtf8(path))
        return QString::fromUtf8(path);
    QString shown;
    for (const char byte : path) {
        const auto value = uchar(byte);
        if (value >= 0x20 && value < 0x7f)
            shown += QLatin1Char(byte);
        else
            shown += QStringLiteral("\\x%1").arg(uint(value), 2, 16, QLatin1Char('0'));
    }
    return shown;
}

Identity identityOf(int fd)
{
    struct stat status{};
    if (fd < 0 || ::fstat(fd, &status) != 0)
        return {};
    return Identity{quint64(status.st_dev), quint64(status.st_ino)};
}

fs::Fd openFolder(const QString &path, int *error)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && error)
        *error = errno;
    return fs::Fd(fd);
}

fs::Fd openChild(int parent, const QString &name, int *error)
{
    const int fd = fs::openBeneath(parent, QFile::encodeName(name), O_RDONLY | O_DIRECTORY);
    if (fd < 0 && error)
        *error = errno;
    return fs::Fd(fd);
}

bool isWithin(int inner, const Identity &outer)
{
    fs::Fd current(::fcntl(inner, F_DUPFD_CLOEXEC, 0));
    for (int depth = 0; current.valid() && depth < 4096; ++depth) {
        const Identity here = identityOf(current.get());
        if (!here.valid())
            return false;
        if (here == outer)
            return true;
        fs::Fd up(::openat(current.get(), "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (!up.valid() || identityOf(up.get()) == here)
            return false;
        current = std::move(up);
    }
    return false;
}

bool Control::stopped() const
{
    return (cancel && cancel->cancelled()) || (stop && stop->load(std::memory_order_relaxed));
}

// ---- the manifest ----------------------------------------------------------------

QByteArray Manifest::toJson() const
{
    QJsonArray list;
    for (const Entry &entry : entries) {
        QJsonObject object{{QStringLiteral("k"), entry.kind == Kind::Directory ? QStringLiteral("d") : entry.kind == Kind::Link ? QStringLiteral("l") : QStringLiteral("f")},
                           {QStringLiteral("m"), double(entry.mode)},
                           {QStringLiteral("g"), double(entry.gid)},
                           {QStringLiteral("s"), QString::number(entry.size)},
                           {QStringLiteral("a"), QString::number(entry.atimeNs)},
                           {QStringLiteral("t"), QString::number(entry.mtimeNs)},
                           {QStringLiteral("c"), QString::number(entry.ctimeNs)},
                           {QStringLiteral("i"), QString::number(entry.inode)},
                           {QStringLiteral("n"), QString::number(entry.links)},
                           {QStringLiteral("h"), QString::fromLatin1(entry.digest.toBase64())}};
        // A name that is not valid UTF-8 as its bytes, in base64.
        const auto putPath = [&object](const char *text, const char *bytes, const QByteArray &path) {
            if (validUtf8(path))
                object.insert(QLatin1String(text), QString::fromUtf8(path));
            else
                object.insert(QLatin1String(bytes), QString::fromLatin1(path.toBase64()));
        };
        putPath("p", "P", entry.path);
        if (!entry.linkOf.isEmpty())
            putPath("o", "O", entry.linkOf);
        if (entry.copyInode != 0) {
            object.insert(QStringLiteral("I"), QString::number(entry.copyInode));
            object.insert(QStringLiteral("C"), QString::number(entry.copyCtimeNs));
        }
        if (entry.ownCopy)
            object.insert(QStringLiteral("w"), true);
        if (entry.copyMtimeNs >= 0)
            object.insert(QStringLiteral("T"), QString::number(entry.copyMtimeNs));
        list.append(object);
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("format"), 1},
                                     {QStringLiteral("id"), id},
                                     {QStringLiteral("bytes"), QString::number(bytes)},
                                     {QStringLiteral("files"), QString::number(files)},
                                     {QStringLiteral("entries"), list}})
        .toJson(QJsonDocument::Compact);
}

std::optional<Manifest> Manifest::fromJson(const QByteArray &bytes)
{
    QJsonParseError parsed{};
    const QJsonObject root = QJsonDocument::fromJson(bytes, &parsed).object();
    if (parsed.error != QJsonParseError::NoError || root.value(QStringLiteral("format")).toInt() != 1)
        return std::nullopt;
    Manifest manifest;
    manifest.id = root.value(QStringLiteral("id")).toString();
    manifest.bytes = root.value(QStringLiteral("bytes")).toString().toLongLong();
    manifest.files = root.value(QStringLiteral("files")).toString().toLongLong();
    for (const QJsonValue value : root.value(QStringLiteral("entries")).toArray()) {
        const QJsonObject object = value.toObject();
        Entry entry;
        const auto pathOf = [&object](const char *text, const char *bytes) {
            return object.contains(QLatin1String(bytes)) ? QByteArray::fromBase64(object.value(QLatin1String(bytes)).toString().toLatin1())
                                                         : object.value(QLatin1String(text)).toString().toUtf8();
        };
        entry.path = pathOf("p", "P");
        if (entry.path != ".") {
            if (entry.path.isEmpty() || entry.path.startsWith('/'))
                return std::nullopt;
            for (const QByteArray &part : entry.path.split('/'))
                if (!fs::isComponent(part))
                    return std::nullopt;
        }
        const QString kind = object.value(QStringLiteral("k")).toString();
        if (kind != QLatin1String("d") && kind != QLatin1String("f") && kind != QLatin1String("l"))
            return std::nullopt;
        entry.kind = kind == QLatin1String("d") ? Kind::Directory : kind == QLatin1String("l") ? Kind::Link : Kind::File;
        entry.mode = quint32(object.value(QStringLiteral("m")).toInteger());
        entry.gid = quint32(object.value(QStringLiteral("g")).toInteger());
        entry.size = object.value(QStringLiteral("s")).toString().toULongLong();
        entry.atimeNs = object.value(QStringLiteral("a")).toString().toLongLong();
        entry.mtimeNs = object.value(QStringLiteral("t")).toString().toLongLong();
        entry.ctimeNs = object.value(QStringLiteral("c")).toString().toLongLong();
        entry.inode = object.value(QStringLiteral("i")).toString().toULongLong();
        entry.links = object.value(QStringLiteral("n")).toString().toULongLong();
        entry.digest = QByteArray::fromBase64(object.value(QStringLiteral("h")).toString().toLatin1());
        entry.linkOf = pathOf("o", "O");
        entry.copyInode = object.value(QStringLiteral("I")).toString().toULongLong();
        entry.copyCtimeNs = object.value(QStringLiteral("C")).toString().toLongLong();
        entry.ownCopy = object.value(QStringLiteral("w")).toBool();
        entry.copyMtimeNs = object.contains(QStringLiteral("T")) ? object.value(QStringLiteral("T")).toString().toLongLong() : -1;
        manifest.entries.push_back(entry);
    }
    if (manifest.entries.empty() || manifest.entries.front().path != ".")
        return std::nullopt;
    return manifest;
}

const Entry *Manifest::find(const QByteArray &path) const
{
    for (const Entry &entry : entries)
        if (entry.path == path)
            return &entry;
    return nullptr;
}

// ---- scan -----------------------------------------------------------------------------

namespace {

struct Scanner {
    const QString &shown;
    Manifest &manifest;
    QList<QByteArray> skip, ownCopy, dropWhenOnlySkipped;
    QList<std::pair<QByteArray, qint64>> copyMtimes;
    std::function<bool(const QByteArray &)> keepAtRoot;
    bool leftOut = false;
    std::map<std::pair<quint64, quint64>, QByteArray> seen;
    uid_t owner = ::geteuid();

    Entry entryOf(const QByteArray &path, const struct stat &status) const
    {
        Entry entry;
        entry.path = path;
        entry.kind = kindOf(status);
        entry.mode = quint32(status.st_mode & 07777);
        entry.gid = quint32(status.st_gid);
        entry.size = entry.kind == Kind::File ? quint64(status.st_size) : 0;
        entry.atimeNs = nanoseconds(status.st_atim);
        entry.mtimeNs = nanoseconds(status.st_mtim);
        entry.ctimeNs = nanoseconds(status.st_ctim);
        entry.inode = quint64(status.st_ino);
        entry.links = quint64(status.st_nlink);
        for (const auto &[at, time] : copyMtimes)
            if (at == path)
                entry.copyMtimeNs = time;
        return entry;
    }

    Outcome walk(int dir, const QByteArray &relative)
    {
        const QString where = join(shown, relative);
        const auto names = fs::namesIn(dir, where);
        if (!names)
            return failure(QStringLiteral("io"), names.error().message);
        QList<QByteArray> sorted = *names;
        std::sort(sorted.begin(), sorted.end());
        for (const QByteArray &name : sorted) {
            const QByteArray path = childOf(relative, name);
            if (skip.contains(path))
                continue;
            if (keepAtRoot && relative == "." && !keepAtRoot(name)) {
                leftOut = true;
                continue;
            }
            struct stat status{};
            if (!fs::statAt(dir, name, status))
                return ioFailure(QStringLiteral("cannot inspect %1").arg(join(shown, path)), errno);
            if (!S_ISDIR(status.st_mode) && !S_ISREG(status.st_mode) && !S_ISLNK(status.st_mode))
                return failure(QStringLiteral("special-file"),
                               QStringLiteral("%1 is neither a file, a folder nor a link; Tavern does not copy it").arg(join(shown, path)));
            if (status.st_uid != owner)
                return failure(QStringLiteral("foreign-owner"),
                               QStringLiteral("%1 belongs to another user; Tavern moves only what is yours").arg(join(shown, path)));
            if (S_ISDIR(status.st_mode)) {
                const int fd = fs::openBeneath(dir, name, O_RDONLY | O_DIRECTORY);
                if (fd < 0) {
                    if (errno == EXDEV)
                        return failure(QStringLiteral("mount-inside"),
                                       QStringLiteral("%1 is a mount point (another disk or a mounted folder inside the Tavern folder); unmount "
                                                      "it or move it out first, Tavern does not copy another disk along")
                                           .arg(join(shown, path)));
                    return failure(QStringLiteral("io"), fs::refusedPath(join(shown, path), errno).message);
                }
                const fs::Fd child(fd);
                if (dropWhenOnlySkipped.contains(path)) {
                    const auto inner = fs::namesIn(child.get(), join(shown, path));
                    bool onlySkipped = inner.ok();
                    if (inner)
                        for (const QByteArray &innerName : *inner)
                            if (!skip.contains(path + '/' + innerName))
                                onlySkipped = false;
                    if (onlySkipped)
                        continue;
                }
                manifest.entries.push_back(entryOf(path, status));
                if (const Outcome walked = walk(child.get(), path); !walked.ok())
                    return walked;
                continue;
            }
            Entry entry = entryOf(path, status);
            entry.ownCopy = ownCopy.contains(path);
            if (S_ISLNK(status.st_mode)) {
                entry.digest = linkTextAt(dir, name);
                if (entry.digest.isEmpty())
                    return ioFailure(QStringLiteral("cannot read the link %1").arg(join(shown, path)), errno);
            } else {
                if (status.st_nlink > 1) {
                    const auto key = std::make_pair(quint64(status.st_dev), quint64(status.st_ino));
                    const auto found = seen.find(key);
                    if (found != seen.end())
                        entry.linkOf = found->second;
                    else
                        seen.emplace(key, path);
                }
                if (entry.linkOf.isEmpty() && !entry.ownCopy) {
                    manifest.bytes += qint64(entry.size);
                    ++manifest.files;
                }
            }
            manifest.entries.push_back(entry);
        }
        return {};
    }
};

} // namespace

Outcome scanTree(int root, const QString &shown, const ScanOptions &options, Manifest &manifest)
{
    manifest.entries.clear();
    manifest.bytes = 0;
    manifest.files = 0;
    struct stat status{};
    if (::fstat(root, &status) != 0)
        return ioFailure(QStringLiteral("cannot inspect %1").arg(shown), errno);
    Scanner scanner{shown, manifest, bytesOf(options.skip), bytesOf(options.ownCopy), bytesOf(options.dropWhenOnlySkipped), {}, options.keepAtRoot, false, {}};
    for (const auto &[at, time] : options.copyMtimes)
        scanner.copyMtimes.append({QFile::encodeName(at), time});
    manifest.entries.push_back(scanner.entryOf(QByteArrayLiteral("."), status));
    const Outcome walked = scanner.walk(root, QByteArrayLiteral("."));
    manifest.partial = scanner.leftOut;
    return walked;
}

// ---- copy -------------------------------------------------------------------------------

namespace {

struct Copier {
    int source;
    const QString &sourceShown;
    int target;
    const QString &targetShown;
    const Control &control;
    qint64 bytesDone = 0;
    qint64 filesDone = 0;

    void report() const
    {
        if (control.progress)
            control.progress(bytesDone, filesDone);
    }

    Outcome stopped() const { return failure(QStringLiteral("cancelled"), QStringLiteral("cancelled")); }

    Outcome changed(const QByteArray &path) const
    {
        return failure(QStringLiteral("changed"),
                       QStringLiteral("%1 changed while it was being copied; nothing was moved, try again").arg(join(sourceShown, path)));
    }

    Outcome copyFile(int sourceDir, int targetDir, Entry &entry)
    {
        const QByteArray name = nameOf(entry.path);
        const QString from = join(sourceShown, entry.path), to = join(targetShown, entry.path);
        const fs::Fd in(::openat(sourceDir, name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        if (!in.valid())
            return ioFailure(QStringLiteral("cannot open %1").arg(from), errno);
        struct stat before{};
        if (::fstat(in.get(), &before) != 0 || !S_ISREG(before.st_mode) || quint64(before.st_ino) != entry.inode
            || quint64(before.st_size) != entry.size || !sameTimes(before, entry))
            return changed(entry.path);
        const fs::Fd out(::openat(targetDir, name.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (!out.valid())
            return ioFailure(QStringLiteral("cannot create %1").arg(to), errno);
        QCryptographicHash hash(QCryptographicHash::Md5);
        QByteArray buffer(chunkBytes, Qt::Uninitialized);
        quint64 copied = 0;
        for (;;) {
            if (control.stopped())
                return stopped();
            const ssize_t got = ::read(in.get(), buffer.data(), std::size_t(buffer.size()));
            if (got < 0) {
                if (errno == EINTR)
                    continue;
                return ioFailure(QStringLiteral("cannot read %1").arg(from), errno);
            }
            if (got == 0)
                break;
            hash.addData(QByteArrayView(buffer.constData(), qsizetype(got)));
            for (ssize_t written = 0; written < got;) {
                const ssize_t put = ::write(out.get(), buffer.constData() + written, std::size_t(got - written));
                if (put < 0) {
                    if (errno == EINTR)
                        continue;
                    return ioFailure(QStringLiteral("cannot write %1").arg(to), errno);
                }
                written += put;
            }
            copied += quint64(got);
            bytesDone += qint64(got);
            report();
        }
        if (copied != entry.size)
            return changed(entry.path);
        entry.digest = hash.result().toHex();
        if (const Outcome applied = applyMetadata(in.get(), out.get(), entry, to); !applied.ok())
            return applied;
        struct stat after{};
        if (::fstat(in.get(), &after) != 0 || quint64(after.st_size) != entry.size || !sameTimes(after, entry)
            || nanoseconds(after.st_ctim) != entry.ctimeNs)
            return changed(entry.path);
        ++filesDone;
        report();
        return {};
    }

    Outcome copyEntry(Entry &entry, const std::vector<Entry> &entries)
    {
        if (control.stopped())
            return stopped();
        if (control.checkpoint && !control.point.isEmpty())
            control.checkpoint(control.point);
        const QByteArray parent = parentOf(entry.path);
        int error = 0;
        const fs::Fd sourceDir = openDirectoryAt(source, parent, &error);
        if (!sourceDir.valid())
            return failure(QStringLiteral("changed"), fs::refusedPath(join(sourceShown, parent), error).message);
        const fs::Fd targetDir = openDirectoryAt(target, parent, &error);
        if (!targetDir.valid())
            return failure(QStringLiteral("io"), fs::refusedPath(join(targetShown, parent), error).message);
        const QByteArray name = nameOf(entry.path);
        const QString to = join(targetShown, entry.path);
        switch (entry.kind) {
        case Kind::Directory:
            if (::mkdirat(targetDir.get(), name.constData(), 0700) != 0)
                return ioFailure(QStringLiteral("cannot create %1").arg(to), errno);
            return {};
        case Kind::Link: {
            if (linkTextAt(sourceDir.get(), name) != entry.digest)
                return changed(entry.path);
            if (::symlinkat(entry.digest.constData(), targetDir.get(), name.constData()) != 0)
                return ioFailure(QStringLiteral("cannot make the link %1").arg(to), errno);
            if (::fchownat(targetDir.get(), name.constData(), uid_t(-1), gid_t(entry.gid), AT_SYMLINK_NOFOLLOW) != 0)
                return ioFailure(QStringLiteral("cannot give %1 the group it has now").arg(to), errno);
            const struct timespec times[2] = {timespecOf(entry.atimeNs), timespecOf(entry.mtimeNs)};
            // A link's own times; a file system that keeps none for links is
            // no reason to refuse (nothing reads them).
            static_cast<void>(::utimensat(targetDir.get(), name.constData(), times, AT_SYMLINK_NOFOLLOW));
            return {};
        }
        case Kind::File:
            if (entry.ownCopy)
                return {};
            if (!entry.linkOf.isEmpty()) {
                const fs::Fd firstDir = openDirectoryAt(target, parentOf(entry.linkOf), &error);
                if (!firstDir.valid()
                    || ::linkat(firstDir.get(), nameOf(entry.linkOf).constData(), targetDir.get(), name.constData(), 0) != 0)
                    return ioFailure(QStringLiteral("cannot link %1 to %2").arg(to, join(targetShown, entry.linkOf)), error ? error : errno);
                for (const Entry &first : entries)
                    if (first.path == entry.linkOf)
                        entry.digest = first.digest;
                ++filesDone;
                return {};
            }
            return copyFile(sourceDir.get(), targetDir.get(), entry);
        }
        return {};
    }

    Outcome finishDirectory(const Entry &entry)
    {
        int error = 0;
        const fs::Fd from = openDirectoryAt(source, entry.path, &error);
        if (!from.valid())
            return changed(entry.path);
        const fs::Fd to = openDirectoryAt(target, entry.path, &error);
        if (!to.valid())
            return failure(QStringLiteral("io"), fs::refusedPath(join(targetShown, entry.path), error).message);
        return applyMetadata(from.get(), to.get(), entry, join(targetShown, entry.path));
    }
};

} // namespace

Outcome copyTree(int source, const QString &sourceShown, int target, const QString &targetShown, Manifest &manifest, const Control &control)
{
    Copier copier{source, sourceShown, target, targetShown, control};
    copier.report();
    for (Entry &entry : manifest.entries) {
        if (entry.path == ".")
            continue;
        if (const Outcome copied = copier.copyEntry(entry, manifest.entries); !copied.ok())
            return copied;
    }
    // Directories last, deepest first (their times would change with every
    // entry made in them), the root at the very end.
    for (auto it = manifest.entries.rbegin(); it != manifest.entries.rend(); ++it) {
        if (it->kind != Kind::Directory)
            continue;
        if (copier.control.stopped())
            return copier.stopped();
        if (const Outcome finished = copier.finishDirectory(*it); !finished.ok())
            return finished;
    }
    // What the copy wrote, as it is now that nothing more is written in it.
    for (Entry &entry : manifest.entries) {
        struct stat status{};
        const bool root = entry.path == ".";
        int error = 0;
        const fs::Fd dir = openDirectoryAt(target, root ? QByteArray() : parentOf(entry.path), &error);
        if (!dir.valid() || !(root ? ::fstat(dir.get(), &status) == 0 : fs::statAt(dir.get(), nameOf(entry.path), status)))
            return ioFailure(QStringLiteral("cannot inspect %1").arg(join(targetShown, entry.path)), dir.valid() ? errno : error);
        entry.copyInode = quint64(status.st_ino);
        entry.copyCtimeNs = nanoseconds(status.st_ctim);
    }
    if (::syncfs(target) != 0)
        return ioFailure(QStringLiteral("cannot flush %1 to its disk").arg(targetShown), errno);
    return {};
}

// ---- verify ------------------------------------------------------------------------------

Outcome verifyCopy(int source, const QString &sourceShown, int target, const QString &targetShown, const Manifest &manifest, const Control &control)
{
    qint64 bytesDone = 0, filesDone = 0;
    std::map<QByteArray, quint64> targetInodes;
    QByteArray buffer(chunkBytes, Qt::Uninitialized);
    const auto differs = [&targetShown, &sourceShown](const QByteArray &path) {
        return failure(QStringLiteral("io"), QStringLiteral("the copy %1 differs from %2").arg(join(targetShown, path), join(sourceShown, path)));
    };
    for (const Entry &entry : manifest.entries) {
        if (control.stopped())
            return failure(QStringLiteral("cancelled"), QStringLiteral("cancelled"));
        const QByteArray parent = parentOf(entry.path);
        const bool root = entry.path == ".";
        int error = 0;
        const fs::Fd sourceDir = openDirectoryAt(source, root ? QByteArray() : parent, &error);
        const fs::Fd targetDir = openDirectoryAt(target, root ? QByteArray() : parent, &error);
        if (!sourceDir.valid() || !targetDir.valid())
            return differs(entry.path);
        struct stat here{}, there{};
        const QByteArray name = nameOf(entry.path);
        const bool sourceThere = root ? ::fstat(sourceDir.get(), &here) == 0 : fs::statAt(sourceDir.get(), name, here);
        const bool targetThere = root ? ::fstat(targetDir.get(), &there) == 0 : fs::statAt(targetDir.get(), name, there);
        // The source as it was recorded: nothing replaced, written, added or
        // removed since (a directory's time says the last).
        if (!sourceThere || kindOf(here) != entry.kind || quint64(here.st_ino) != entry.inode
            || (entry.kind != Kind::Link && !(root && manifest.partial) && !sameTimes(here, entry)) || (entry.kind == Kind::File && quint64(here.st_size) != entry.size))
            return failure(QStringLiteral("changed"),
                           QStringLiteral("%1 changed while it was being copied; nothing was moved, try again").arg(join(sourceShown, entry.path)));
        if (entry.ownCopy)
            continue;
        const qint64 mtime = entry.copyMtimeNs >= 0 ? entry.copyMtimeNs : entry.mtimeNs;
        if (!targetThere || kindOf(there) != entry.kind || quint32(there.st_gid) != entry.gid
            || (entry.kind != Kind::Link && quint32(there.st_mode & 07777) != entry.mode)
            || (entry.kind != Kind::Link && nanoseconds(there.st_mtim) != mtime) || (entry.kind == Kind::File && quint64(there.st_size) != entry.size))
            return differs(entry.path);
        if (entry.kind == Kind::Link) {
            if (linkTextAt(targetDir.get(), name) != entry.digest)
                return differs(entry.path);
            continue;
        }
        // The access lists and attributes, byte for byte.
        const fs::Fd from(root ? ::fcntl(sourceDir.get(), F_DUPFD_CLOEXEC, 0)
                               : ::openat(sourceDir.get(), name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (entry.kind == Kind::Directory ? O_DIRECTORY : 0)));
        const fs::Fd to(root ? ::fcntl(targetDir.get(), F_DUPFD_CLOEXEC, 0)
                             : ::openat(targetDir.get(), name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (entry.kind == Kind::Directory ? O_DIRECTORY : 0)));
        std::map<QByteArray, QByteArray> a, b;
        if (!from.valid() || !to.valid() || !attributesOf(from.get(), a, &error) || !attributesOf(to.get(), b, &error) || a != b)
            return differs(entry.path);
        if (entry.kind != Kind::File)
            continue;
        targetInodes[entry.path] = quint64(there.st_ino);
        if (!entry.linkOf.isEmpty()) {
            if (targetInodes[entry.linkOf] != quint64(there.st_ino))
                return differs(entry.path);
            continue;
        }
        QCryptographicHash hash(QCryptographicHash::Md5);
        for (;;) {
            if (control.stopped())
                return failure(QStringLiteral("cancelled"), QStringLiteral("cancelled"));
            const ssize_t got = ::read(to.get(), buffer.data(), std::size_t(buffer.size()));
            if (got < 0) {
                if (errno == EINTR)
                    continue;
                return ioFailure(QStringLiteral("cannot read %1").arg(join(targetShown, entry.path)), errno);
            }
            if (got == 0)
                break;
            hash.addData(QByteArrayView(buffer.constData(), qsizetype(got)));
            bytesDone += qint64(got);
            if (control.progress)
                control.progress(bytesDone, filesDone);
        }
        if (hash.result().toHex() != entry.digest)
            return failure(QStringLiteral("io"),
                           QStringLiteral("the copy %1 does not have the bytes of %2").arg(join(targetShown, entry.path), join(sourceShown, entry.path)));
        ++filesDone;
        if (control.progress)
            control.progress(bytesDone, filesDone);
    }
    return {};
}

// ---- remove ------------------------------------------------------------------------------

QString Removed::describe(const QString &where) const
{
    QStringList parts;
    if (!changed.isEmpty())
        parts << QStringLiteral("changed after the copy was checked: %1").arg(changed.join(QStringLiteral(", ")));
    if (!added.isEmpty())
        parts << QStringLiteral("added after the copy was made: %1").arg(added.join(QStringLiteral(", ")));
    QString text;
    if (!parts.isEmpty())
        text = QStringLiteral("kept in %1, as they were %2; the new folder has them as they were when copied")
                   .arg(where, parts.join(QStringLiteral("; and ")));
    if (!error.isEmpty())
        text = text.isEmpty() ? error : text + QStringLiteral("; ") + error;
    return text;
}

Removed removeVerified(int source, const QString &sourceShown, const Manifest &manifest, const Control &control)
{
    Removed removed;
    std::set<QByteArray> listed;
    for (const Entry &entry : manifest.entries)
        listed.insert(entry.path);
    for (auto it = manifest.entries.rbegin(); it != manifest.entries.rend(); ++it) {
        const Entry &entry = *it;
        if (entry.path == ".")
            continue;
        if (control.checkpoint && !control.point.isEmpty())
            control.checkpoint(control.point);
        int error = 0;
        const fs::Fd dir = openDirectoryAt(source, parentOf(entry.path), &error);
        if (!dir.valid()) {
            if (error != ENOENT)
                removed.changed << shownName(entry.path);
            continue;
        }
        const QByteArray name = nameOf(entry.path);
        struct stat now{};
        if (!fs::statAt(dir.get(), name, now)) {
            if (errno != ENOENT && removed.error.isEmpty())
                removed.error = fs::ioError(QStringLiteral("cannot inspect %1").arg(join(sourceShown, entry.path)), errno).message;
            continue;
        }
        const bool same = kindOf(now) == entry.kind && quint64(now.st_ino) == entry.inode;
        if (entry.kind == Kind::Directory) {
            if (!same) {
                removed.changed << shownName(entry.path);
                continue;
            }
            if (::unlinkat(dir.get(), name.constData(), AT_REMOVEDIR) == 0)
                continue;
            if (errno != ENOTEMPTY && errno != EEXIST) {
                if (removed.error.isEmpty())
                    removed.error = fs::ioError(QStringLiteral("cannot remove %1").arg(join(sourceShown, entry.path)), errno).message;
                continue;
            }
            // Holds what came in later: named, and left.
            const fs::Fd inner = openDirectoryAt(dir.get(), name, &error);
            const auto names = inner.valid() ? fs::namesIn(inner.get(), join(sourceShown, entry.path)) : Result<QList<QByteArray>>(QList<QByteArray>{});
            if (names)
                for (const QByteArray &child : *names) {
                    const QByteArray path = entry.path + '/' + child;
                    if (listed.find(path) == listed.end())
                        removed.added << shownName(path);
                }
            continue;
        }
        bool unchanged = same;
        if (entry.kind == Kind::File)
            unchanged = unchanged && quint64(now.st_size) == entry.size && sameTimes(now, entry)
                        && (entry.links > 1 || now.st_nlink > 1 || nanoseconds(now.st_ctim) == entry.ctimeNs);
        else
            unchanged = unchanged && linkTextAt(dir.get(), name) == entry.digest;
        if (!unchanged) {
            removed.changed << shownName(entry.path);
            continue;
        }
        if (::unlinkat(dir.get(), name.constData(), 0) != 0 && errno != ENOENT && removed.error.isEmpty())
            removed.error = fs::ioError(QStringLiteral("cannot remove %1").arg(join(sourceShown, entry.path)), errno).message;
    }
    // What came in at the root.
    if (const auto names = fs::namesIn(source, sourceShown)) {
        for (const QByteArray &child : *names)
            if (listed.find(child) == listed.end())
                removed.added << shownName(child);
        removed.empty = names->isEmpty();
    }
    std::sort(removed.changed.begin(), removed.changed.end());
    std::sort(removed.added.begin(), removed.added.end());
    removed.added.removeDuplicates();
    return removed;
}

Status removeOwnedDirectory(int parent, const QString &name, const Identity &expected, const QString &shown)
{
    const QByteArray native = QFile::encodeName(name);
    struct stat status{};
    if (!fs::statAt(parent, native, status))
        return errno == ENOENT ? Status{} : Status(fs::ioError(QStringLiteral("cannot inspect %1").arg(shown), errno));
    if (!S_ISDIR(status.st_mode) || Identity{quint64(status.st_dev), quint64(status.st_ino)} != expected)
        return makeError(ErrorKind::Ambiguous, QStringLiteral("%1 is not the directory this move made; it is left as it is").arg(shown));
    return fs::removeAt(parent, native, shown);
}

QString CopyRemoval::describe(const QString &where) const
{
    QStringList parts;
    if (notTheCopy)
        parts << QStringLiteral("%1 is not the copy this move made; it is left as it is").arg(where);
    if (!changed.isEmpty())
        parts << QStringLiteral("kept in %1, as they changed after the copy wrote them: %2").arg(where, changed.join(QStringLiteral(", ")));
    if (!added.isEmpty())
        parts << QStringLiteral("kept in %1, as the copy did not make them: %2").arg(where, added.join(QStringLiteral(", ")));
    if (!error.isEmpty())
        parts << error;
    return parts.join(QStringLiteral("; "));
}

CopyRemoval removeCopy(int parent, const QString &name, const Identity &expected, const Manifest &manifest, const QString &shown)
{
    CopyRemoval removal;
    int failed = 0;
    const fs::Fd root = openChild(parent, name, &failed);
    if (!root.valid()) {
        if (failed == ENOENT)
            removal.gone = true;
        else
            removal.error = fs::ioError(QStringLiteral("cannot open %1").arg(shown), failed).message;
        return removal;
    }
    if (identityOf(root.get()) != expected) {
        removal.notTheCopy = true;
        return removal;
    }
    std::set<QByteArray> listed;
    for (const Entry &entry : manifest.entries)
        listed.insert(entry.path);
    for (auto it = manifest.entries.rbegin(); it != manifest.entries.rend(); ++it) {
        const Entry &entry = *it;
        if (entry.path == ".")
            continue;
        const fs::Fd dir = openDirectoryAt(root.get(), parentOf(entry.path), &failed);
        if (!dir.valid()) {
            if (failed != ENOENT && removal.error.isEmpty())
                removal.error = fs::ioError(QStringLiteral("cannot open %1").arg(join(shown, parentOf(entry.path))), failed).message;
            continue;
        }
        const QByteArray child = nameOf(entry.path);
        struct stat now{};
        if (!fs::statAt(dir.get(), child, now)) {
            if (errno != ENOENT && removal.error.isEmpty())
                removal.error = fs::ioError(QStringLiteral("cannot inspect %1").arg(join(shown, entry.path)), errno).message;
            continue;
        }
        if (kindOf(now) != entry.kind || entry.copyInode == 0 || quint64(now.st_ino) != entry.copyInode) {
            removal.changed << shownName(entry.path);
            continue;
        }
        if (entry.kind == Kind::Directory) {
            if (::unlinkat(dir.get(), child.constData(), AT_REMOVEDIR) == 0)
                continue;
            if (errno != ENOTEMPTY && errno != EEXIST) {
                if (removal.error.isEmpty())
                    removal.error = fs::ioError(QStringLiteral("cannot remove %1").arg(join(shown, entry.path)), errno).message;
                continue;
            }
            const fs::Fd inner = openDirectoryAt(dir.get(), child, &failed);
            if (const auto names = inner.valid() ? fs::namesIn(inner.get(), join(shown, entry.path)) : Result<QList<QByteArray>>(QList<QByteArray>{}))
                for (const QByteArray &name : *names)
                    if (listed.find(entry.path + '/' + name) == listed.end())
                        removal.added << shownName(entry.path + '/' + name);
            continue;
        }
        // Exactly what the copy wrote: its size and times, and (for a file
        // of one name, whose change time no other name moves) its change
        // time; a link's text.
        const qint64 mtime = entry.copyMtimeNs >= 0 ? entry.copyMtimeNs : entry.mtimeNs;
        bool same = true;
        if (entry.ownCopy)
            same = nanoseconds(now.st_ctim) == entry.copyCtimeNs;
        else if (entry.kind == Kind::File)
            same = quint64(now.st_size) == entry.size && nanoseconds(now.st_mtim) == mtime
                && (entry.links > 1 || now.st_nlink > 1 || nanoseconds(now.st_ctim) == entry.copyCtimeNs);
        else
            same = linkTextAt(dir.get(), child) == entry.digest && nanoseconds(now.st_ctim) == entry.copyCtimeNs;
        if (!same) {
            removal.changed << shownName(entry.path);
            continue;
        }
        if (::unlinkat(dir.get(), child.constData(), 0) != 0 && errno != ENOENT && removal.error.isEmpty())
            removal.error = fs::ioError(QStringLiteral("cannot remove %1").arg(join(shown, entry.path)), errno).message;
    }
    if (const auto names = fs::namesIn(root.get(), shown))
        for (const QByteArray &child : *names)
            if (listed.find(child) == listed.end())
                removal.added << shownName(child);
    std::sort(removal.changed.begin(), removal.changed.end());
    std::sort(removal.added.begin(), removal.added.end());
    removal.added.removeDuplicates();
    if (::unlinkat(parent, QFile::encodeName(name).constData(), AT_REMOVEDIR) == 0) {
        removal.gone = true;
    } else if (errno != ENOTEMPTY && errno != EEXIST && removal.error.isEmpty()) {
        removal.error = fs::ioError(QStringLiteral("cannot remove %1").arg(shown), errno).message;
    }
    return removal;
}

QStringList checkPlaced(int target, const Manifest &manifest)
{
    QStringList differences;
    for (const Entry &entry : manifest.entries) {
        if (entry.path == ".")
            continue;
        int error = 0;
        const fs::Fd dir = openDirectoryAt(target, parentOf(entry.path), &error);
        struct stat now{};
        if (!dir.valid() || !fs::statAt(dir.get(), nameOf(entry.path), now)) {
            differences << QStringLiteral("missing: %1").arg(shownName(entry.path));
            continue;
        }
        bool same = kindOf(now) == entry.kind;
        if (same && !entry.ownCopy) {
            if (entry.kind == Kind::File)
                same = quint64(now.st_size) == entry.size && nanoseconds(now.st_mtim) == (entry.copyMtimeNs >= 0 ? entry.copyMtimeNs : entry.mtimeNs);
            else if (entry.kind == Kind::Link)
                same = linkTextAt(dir.get(), nameOf(entry.path)) == entry.digest;
        }
        if (!same)
            differences << QStringLiteral("changed: %1").arg(shownName(entry.path));
    }
    return differences;
}

} // namespace tavern::locations::tree
