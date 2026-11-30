// SPDX-License-Identifier: GPL-3.0-or-later
#include "objectstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "archiveindex.h"
#include "dirhandle.h"
#include "fileindex.h"
#include "tactconfig.h"

namespace tavern {

namespace {

constexpr char temporaryDirectory[] = "tmp";
constexpr char lockName[] = "lock";
constexpr StoreArea allAreas[] = {StoreArea::Content, StoreArea::Config, StoreArea::Encoded, StoreArea::Index};
constexpr qint64 maxMarkerBytes = 4096;

Error fileError(const QString &message)
{
    return makeError(ErrorKind::Io, QStringLiteral("store: ") + message);
}

Error missing(const QString &message)
{
    return makeError(ErrorKind::NotFound, QStringLiteral("store: ") + message);
}

QString errnoText()
{
    return QString::fromLocal8Bit(std::strerror(errno));
}

QByteArray areaName(StoreArea area)
{
    return QByteArray(storeAreaName(area).data(), storeAreaName(area).size());
}

bool isLowerHex(QByteArrayView text)
{
    for (const char c : text)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

// The key an object's file name stands for in `area`, or nullopt when the
// name is not an object's name there.
std::optional<Md5> keyOfName(StoreArea area, QByteArrayView directory, QByteArrayView name)
{
    QByteArrayView hex = name;
    if (area == StoreArea::Index) {
        if (!name.endsWith(".index"))
            return std::nullopt;
        hex = name.chopped(6);
    }
    if (hex.size() != 32 || !isLowerHex(hex))
        return std::nullopt;
    if (area == StoreArea::Content && directory != hex.first(2))
        return std::nullopt;
    return md5FromHex(QString::fromLatin1(hex));
}

Md5 digestToMd5(const QByteArray &digest)
{
    Md5 key{};
    for (qsizetype i = 0; i < qsizetype(key.size()) && i < digest.size(); ++i)
        key[static_cast<std::size_t>(i)] = static_cast<quint8>(digest.at(i));
    return key;
}

void add(StoreAreaUsage &usage, qint64 bytes)
{
    ++usage.objects;
    usage.bytes += bytes;
}

StoreAreaUsage &usageOf(StoreUsage &usage, StoreArea area)
{
    switch (area) {
    case StoreArea::Content: return usage.content;
    case StoreArea::Config: return usage.config;
    case StoreArea::Encoded: return usage.encoded;
    case StoreArea::Index: return usage.index;
    }
    return usage.strays;
}

// The object's directory below the root and its name there.
std::pair<QString, QString> placeOf(StoreArea area, const Md5 &key)
{
    const QString hex = toHex(key);
    const QString base = storeAreaName(area);
    switch (area) {
    case StoreArea::Content: return {base + u'/' + QStringView(hex).first(2), hex};
    case StoreArea::Index: return {base, hex + QLatin1String(".index")};
    case StoreArea::Config:
    case StoreArea::Encoded: break;
    }
    return {base, hex};
}

struct Found {
    StoreArea area = StoreArea::Content;
    // nullopt for a stray: something in an area that is not an object.
    std::optional<Md5> key;
    // Below the root.
    QString directory;
    QByteArray name;
    qint64 size = 0;
};

// Everything under the four areas, object or not, through handles: a link
// is never followed and never counts as an object.
Result<QList<Found>> scan(int root)
{
    QList<Found> found;
    for (const StoreArea area : allAreas) {
        const QString base = storeAreaName(area);
        struct stat there{};
        if (!fs::statAt(root, QFile::encodeName(base), there) && errno == ENOENT)
            continue;
        auto areaFd = fs::openDirectoryBeneath(root, base, base);
        if (!areaFd)
            return areaFd.error();
        const auto names = fs::namesIn(areaFd->get(), base);
        if (!names)
            return names.error();
        for (const QByteArray &name : *names) {
            struct stat status{};
            if (!fs::statAt(areaFd->get(), name, status))
                continue;
            if (area == StoreArea::Content && S_ISDIR(status.st_mode) && name.size() == 2 && isLowerHex(name)) {
                const QString inner = base + u'/' + QString::fromLatin1(name);
                auto fan = fs::openDirectoryBeneath(root, inner, inner);
                if (!fan)
                    return fan.error();
                const auto files = fs::namesIn(fan->get(), inner);
                if (!files)
                    return files.error();
                for (const QByteArray &file : *files) {
                    struct stat entry{};
                    if (!fs::statAt(fan->get(), file, entry))
                        continue;
                    const bool regular = S_ISREG(entry.st_mode);
                    found.append(Found{area, regular ? keyOfName(area, name, file) : std::nullopt, inner, file,
                                       regular ? qint64(entry.st_size) : 0});
                }
                continue;
            }
            const bool regular = S_ISREG(status.st_mode);
            found.append(Found{area, regular && area != StoreArea::Content ? keyOfName(area, {}, name) : std::nullopt, base, name,
                               regular ? qint64(status.st_size) : 0});
        }
    }
    return found;
}

// Writes all of `bytes` to `fd`, through short writes and signals.
bool writeAll(int fd, QByteArrayView bytes)
{
    const char *data = bytes.data();
    qsizetype left = bytes.size();
    while (left > 0) {
        const ssize_t done = ::write(fd, data, static_cast<std::size_t>(left));
        if (done < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        data += done;
        left -= done;
    }
    return true;
}

// --- recognition ------------------------------------------------------------

enum class Recognised : quint8 { Empty, Marked, Earlier };

// The marker's exact bytes: writeMarker writes nothing else.
QByteArray markerBytes()
{
    return QJsonDocument(QJsonObject{{QStringLiteral("kind"), QStringLiteral("tavern-store")}, {QStringLiteral("format"), storeFormat}})
               .toJson(QJsonDocument::Compact)
           + '\n';
}

// "tavern-store.json.part" (the name an earlier writeMarker used) or
// "tavern-store.json.part-XXXXXX" (one per writer, the name now).
bool isMarkerPartName(const QByteArray &name)
{
    const QByteArray part = QByteArray(storeMarkerName) + ".part";
    if (name == part)
        return true;
    if (name.size() != part.size() + 7 || !name.startsWith(part + '-'))
        return false;
    for (const char c : name.mid(part.size() + 1))
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            return false;
    return true;
}

// A part file a writeMarker killed in the middle left: a regular file of
// this user under a part name, holding a beginning of the marker's bytes
// (none of them, too). So an interrupted first marking is taken up again,
// and nothing else under that name is.
bool isOwnMarkerPart(int root, const QByteArray &name)
{
    if (!isMarkerPartName(name))
        return false;
    fs::Fd fd(::openat(root, name.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat status{};
    if (!fd.valid() || ::fstat(fd.get(), &status) != 0 || !S_ISREG(status.st_mode) || status.st_uid != ::geteuid())
        return false;
    const QByteArray expected = markerBytes();
    if (status.st_size > expected.size())
        return false;
    QByteArray bytes(expected.size() + 1, Qt::Uninitialized);
    const ssize_t got = ::pread(fd.get(), bytes.data(), std::size_t(bytes.size()), 0);
    return got >= 0 && got <= expected.size() && expected.startsWith(QByteArrayView(bytes.constData(), got));
}

// The earlier store's lock file: a regular file of a few bytes, the
// process number of its last holder (digits and a newline, "?" when unknown).
bool isEarlierLock(int root)
{
    struct stat status{};
    if (!fs::statAt(root, lockName, status) || !S_ISREG(status.st_mode) || status.st_size > 64)
        return false;
    fs::Fd lock(::openat(root, lockName, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    char text[65] = {};
    const ssize_t got = lock.valid() ? ::read(lock.get(), text, 64) : -1;
    if (got < 0)
        return false;
    for (ssize_t i = 0; i < got; ++i)
        if (!((text[i] >= '0' && text[i] <= '9') || text[i] == '\n' || text[i] == '?'))
            return false;
    return true;
}

// A store from before the marker: only its own names at the top, each of
// its type, and every entry below shaped like what the store writes there.
// And positive evidence, not only the absence of strangers: the lock file and every area directory, which every open of the
// earlier store made (lock first, then the four areas, then tmp/), so a
// directory with a file "lock" of digits alone is no store.
bool looksLikeEarlierStore(int root, const QList<QByteArray> &names)
{
    if (!names.contains(QByteArray(lockName)))
        return false;
    for (const StoreArea area : allAreas)
        if (!names.contains(areaName(area)))
            return false;
    for (const QByteArray &name : names) {
        struct stat status{};
        if (!fs::statAt(root, name, status))
            return false;
        if (name == lockName) {
            if (!isEarlierLock(root))
                return false;
            continue;
        }
        if (!S_ISDIR(status.st_mode))
            return false;
        auto inner = fs::openDirectoryBeneath(root, QString::fromLatin1(name), QString::fromLatin1(name));
        if (!inner)
            return false;
        const auto entries = fs::namesIn(inner->get(), QString::fromLatin1(name));
        if (!entries)
            return false;
        std::optional<StoreArea> area;
        for (const StoreArea candidate : allAreas)
            if (name == areaName(candidate))
                area = candidate;
        if (!area && name != temporaryDirectory)
            return false;
        for (const QByteArray &entry : *entries) {
            struct stat child{};
            if (!fs::statAt(inner->get(), entry, child))
                return false;
            if (!area) {
                // tmp/: only the store's own partial writes.
                if (!S_ISREG(child.st_mode) || !entry.endsWith(".part") || entry.size() != 21 || !isLowerHex(entry.first(16)))
                    return false;
                continue;
            }
            if (*area == StoreArea::Content) {
                if (!S_ISDIR(child.st_mode) || entry.size() != 2 || !isLowerHex(entry))
                    return false;
                auto fan = fs::openDirectoryBeneath(inner->get(), QString::fromLatin1(entry), QString::fromLatin1(entry));
                if (!fan)
                    return false;
                const auto files = fs::namesIn(fan->get(), QString::fromLatin1(entry));
                if (!files)
                    return false;
                for (const QByteArray &file : *files) {
                    struct stat object{};
                    if (!fs::statAt(fan->get(), file, object) || !S_ISREG(object.st_mode) || !keyOfName(*area, entry, file))
                        return false;
                }
                continue;
            }
            if (!S_ISREG(child.st_mode) || !keyOfName(*area, {}, entry))
                return false;
        }
    }
    return true;
}

Result<Recognised> recognise(int root, const QString &path)
{
    struct stat status{};
    if (fs::statAt(root, storeMarkerName, status)) {
        if (!S_ISREG(status.st_mode) || status.st_size > maxMarkerBytes)
            return makeError(ErrorKind::Unsupported, QStringLiteral("store: %1/%2 is not a store marker; the directory is left as it is")
                                                         .arg(path, QLatin1String(storeMarkerName)));
        fs::Fd marker(::openat(root, storeMarkerName, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        QByteArray bytes(maxMarkerBytes + 1, Qt::Uninitialized);
        const ssize_t got = marker.valid() ? ::read(marker.get(), bytes.data(), std::size_t(bytes.size())) : -1;
        if (got < 0)
            return fileError(QStringLiteral("cannot read %1/%2: %3").arg(path, QLatin1String(storeMarkerName), errnoText()));
        bytes.truncate(got);
        const QJsonObject object = QJsonDocument::fromJson(bytes).object();
        if (object.value(QLatin1String("kind")).toString() != QLatin1String("tavern-store"))
            return makeError(ErrorKind::Unsupported, QStringLiteral("store: %1/%2 is not a store marker; the directory is left as it is")
                                                         .arg(path, QLatin1String(storeMarkerName)));
        const int format = object.value(QLatin1String("format")).toInt(-1);
        if (format != storeFormat)
            return makeError(ErrorKind::Unsupported, QStringLiteral("store: %1 is a store of format %2, this Tavern reads format %3; "
                                                                    "it is left as it is")
                                                         .arg(path)
                                                         .arg(format)
                                                         .arg(storeFormat));
        return Recognised::Marked;
    }
    auto names = fs::namesIn(root, path);
    if (!names)
        return names.error();
    // What an interrupted first marking left is the store's own; the
    // writable open removes it once the marker is in place.
    const QByteArray earlierPart = QByteArray(storeMarkerName) + ".part";
    const bool earlierMarking = names->contains(earlierPart) && isOwnMarkerPart(root, earlierPart);
    names->removeIf([root](const QByteArray &name) { return isOwnMarkerPart(root, name); });
    if (names->isEmpty())
        return Recognised::Empty;
    // The Tavern before the per-writer part names wrote
    // the lock first, then "tavern-store.json.part", the marker, the areas.
    // Killed in the part, it left exactly the lock (its process number)
    // and a beginning of the marker under that one name: its own first
    // marking. A numeric lock without that part stays no evidence.
    if (earlierMarking && *names == QList<QByteArray>{QByteArray(lockName)} && isEarlierLock(root))
        return Recognised::Earlier;
    if (looksLikeEarlierStore(root, *names))
        return Recognised::Earlier;
    return makeError(ErrorKind::Unsupported,
                     QStringLiteral("store: %1 is not a Tavern store (no %2, and it holds other files); nothing in it was changed. "
                                    "Give an empty directory, or one Tavern made")
                         .arg(path, QLatin1String(storeMarkerName)));
}

// Marks the directory as a store: the marker's bytes go to a part file of
// this writer's own, are flushed, and the part is linked to the marker's
// name, which fails rather than replaces when another Tavern marked it
// first (then it holds the same bytes). So the marker is never seen half
// written, two first opens at once do not disturb each other, and a kill at
// any moment leaves either the marker or a part file recognise() takes for
// the store's own.
Status writeMarker(int root, const QString &path)
{
    const QByteArray bytes = markerBytes();
    const QByteArray stem = QByteArray(storeMarkerName) + ".part-";
    static constexpr char letters[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    for (int attempt = 0; attempt < 16; ++attempt) {
        QByteArray part = stem;
        for (int i = 0; i < 6; ++i)
            part += letters[QRandomGenerator::system()->bounded(int(sizeof letters - 1))];
        fs::Fd fd(::openat(root, part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644));
        if (!fd.valid()) {
            if (errno == EEXIST)
                continue;
            return fileError(QStringLiteral("cannot write the marker in %1: %2").arg(path, errnoText()));
        }
        if (!writeAll(fd.get(), bytes) || ::fsync(fd.get()) != 0) {
            const QString why = errnoText();
            ::unlinkat(root, part.constData(), 0);
            return fileError(QStringLiteral("cannot write the marker in %1: %2").arg(path, why));
        }
        fd.reset();
        const bool linked = ::linkat(root, part.constData(), root, storeMarkerName, 0) == 0;
        const int error = errno;
        ::unlinkat(root, part.constData(), 0);
        // EEXIST: another Tavern marked it first. ENOENT with the marker
        // there: that Tavern, holding the lock, cleared this part as left
        // over; it opened the store, this open will find it in use.
        struct stat marker{};
        if (!linked && error != EEXIST && !(error == ENOENT && fs::statAt(root, storeMarkerName, marker)))
            return fileError(QStringLiteral("cannot write the marker in %1: %2").arg(path, QString::fromLocal8Bit(std::strerror(error))));
        return fs::syncHandle(root, path);
    }
    return fileError(QStringLiteral("cannot write the marker in %1: no free name for its part file").arg(path));
}

// The part files interrupted markings left (isOwnMarkerPart), once the
// marker is there.
void removeMarkerParts(int root, const QString &path)
{
    const auto names = fs::namesIn(root, path);
    if (!names)
        return;
    for (const QByteArray &name : *names)
        if (isOwnMarkerPart(root, name))
            ::unlinkat(root, name.constData(), 0);
}

// A directory of the store below the root: made if missing, refused if a
// link or anything but a directory stands there.
Status ensureArea(int root, const QByteArray &name, const QString &path)
{
    if (::mkdirat(root, name.constData(), 0755) != 0 && errno != EEXIST)
        return fileError(QStringLiteral("cannot create %1/%2: %3").arg(path, QString::fromLatin1(name), errnoText()));
    struct stat status{};
    if (!fs::statAt(root, name, status) || !S_ISDIR(status.st_mode))
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("store: %1/%2 is not a directory (a symbolic link or a file stands there); nothing was changed")
                             .arg(path, QString::fromLatin1(name)));
    return {};
}

} // namespace

QLatin1StringView storeAreaName(StoreArea area)
{
    switch (area) {
    case StoreArea::Content: return QLatin1StringView("content");
    case StoreArea::Config: return QLatin1StringView("config");
    case StoreArea::Encoded: return QLatin1StringView("blte");
    case StoreArea::Index: return QLatin1StringView("index");
    }
    return QLatin1StringView("content");
}

QString defaultStoreRoot()
{
    QString cache = qEnvironmentVariable("XDG_CACHE_HOME");
    if (cache.isEmpty() || !QDir::isAbsolutePath(cache))
        cache = QDir::homePath() + QLatin1String("/.cache");
    return cache + QLatin1String("/tavern/store");
}

QString resolvedPath(const QString &path)
{
    QString existing = QDir::cleanPath(QDir(path).absolutePath());
    QStringList rest;
    while (!QFileInfo::exists(existing) && existing != QLatin1String("/")) {
        rest.prepend(QFileInfo(existing).fileName());
        existing = QFileInfo(existing).absolutePath();
    }
    QString canonical = QFileInfo(existing).canonicalFilePath();
    if (canonical.isEmpty())
        canonical = existing;
    for (const QString &part : std::as_const(rest))
        canonical = canonical == QLatin1String("/") ? u'/' + part : canonical + u'/' + part;
    return canonical;
}

bool isSameOrInside(const QString &inner, const QString &outer)
{
    const QString a = resolvedPath(inner);
    const QString b = resolvedPath(outer);
    if (a == b)
        return true;
    return a.startsWith(b == QLatin1String("/") ? b : b + u'/');
}

Status checkNotHomeOrRoot(const QString &path, const QString &role)
{
    const QString resolved = resolvedPath(path);
    if (resolved == QLatin1String("/"))
        return makeError(ErrorKind::Unsupported, QStringLiteral("%1 cannot be the %2: it is the root of the file system").arg(path, role));
    const QString home = QDir::homePath();
    if (!home.isEmpty() && home != QLatin1String("/") && isSameOrInside(home, resolved))
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("%1 cannot be the %2: it is the home directory or holds it; give a directory of its own").arg(path, role));
    return {};
}

// --- StoreWriter ----------------------------------------------------------

StoreWriter::StoreWriter(int rootFd, QString temporary, QString finalDirectory, QString finalName, QString finalPath, Md5 key,
                         std::optional<quint64> size, int fd)
    : m_rootFd(rootFd), m_temporary(std::move(temporary)), m_finalDirectory(std::move(finalDirectory)), m_finalName(std::move(finalName)),
      m_final(std::move(finalPath)), m_key(key), m_size(size), m_fd(fd)
{
}

StoreWriter::~StoreWriter()
{
    abort();
}

void StoreWriter::abort()
{
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    if (!m_done) {
        if (auto tmp = fs::openDirectoryBeneath(m_rootFd, QLatin1String(temporaryDirectory), QLatin1String(temporaryDirectory)))
            ::unlinkat(tmp->get(), QFile::encodeName(m_temporary).constData(), 0);
        m_done = true;
    }
}

Status StoreWriter::write(QByteArrayView bytes)
{
    if (m_done || m_fd < 0)
        return fileError(QStringLiteral("write to a finished object %1").arg(toHex(m_key)));
    if (m_size && m_written + quint64(bytes.size()) > *m_size) {
        abort();
        return makeError(ErrorKind::Mismatch, QStringLiteral("store: %1 is longer than its %2 bytes").arg(toHex(m_key)).arg(*m_size));
    }
    if (!writeAll(m_fd, bytes)) {
        const QString why = errnoText();
        abort();
        return fileError(QStringLiteral("cannot write tmp/%1: %2").arg(m_temporary, why));
    }
    m_hash.addData(bytes);
    m_written += quint64(bytes.size());
    return {};
}

Status StoreWriter::commit()
{
    if (m_done || m_fd < 0)
        return fileError(QStringLiteral("commit of a finished object %1").arg(toHex(m_key)));
    if (m_size && m_written != *m_size) {
        const quint64 written = m_written;
        abort();
        return makeError(ErrorKind::Mismatch,
                         QStringLiteral("store: %1 has %2 bytes, expected %3").arg(toHex(m_key)).arg(written).arg(*m_size));
    }
    const Md5 actual = digestToMd5(m_hash.result());
    if (m_checkMd5 && actual != m_key) {
        abort();
        return makeError(ErrorKind::Mismatch, QStringLiteral("store: the content's MD5 %1 is not its key %2").arg(toHex(actual), toHex(m_key)));
    }
    // Data first, name second: once the name exists its bytes are on disk.
    if (::fsync(m_fd) != 0) {
        const QString why = errnoText();
        abort();
        return fileError(QStringLiteral("cannot flush tmp/%1: %2").arg(m_temporary, why));
    }
    ::close(m_fd);
    m_fd = -1;
    auto tmp = fs::openDirectoryBeneath(m_rootFd, QLatin1String(temporaryDirectory), QLatin1String(temporaryDirectory));
    if (!tmp) {
        abort();
        return tmp.error().within(QStringLiteral("store"));
    }
    // The fan-out directory of content/ is made here; it never follows a
    // link (dirhandle.h).
    auto directory = fs::makeDirectoriesBeneath(m_rootFd, m_finalDirectory, m_finalDirectory);
    if (!directory) {
        abort();
        return directory.error().within(QStringLiteral("store"));
    }
    if (::renameat(tmp->get(), QFile::encodeName(m_temporary).constData(), directory->get(), QFile::encodeName(m_finalName).constData()) != 0) {
        const QString why = errnoText();
        abort();
        return fileError(QStringLiteral("cannot rename tmp/%1 to %2: %3").arg(m_temporary, m_final, why));
    }
    m_done = true;
    // The rename itself reaches the disk with the next directory flush: here
    // for metadata, at ObjectStore::sync() for content (one flush for many
    // objects; until then a power cut can only lose the name, never leave a
    // name on a half file, because the data was flushed before the rename).
    if (m_syncDirectory)
        return fs::syncHandle(directory->get(), m_final);
    return {};
}

// --- ObjectStore ----------------------------------------------------------

// flock(2) on <root>/lock; see objectstore.h. The file is never removed, so
// every process locks the same inode.
struct ObjectStore::Lock {
    int fd = -1;
    Lock() = default;
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
    ~Lock()
    {
        if (fd >= 0)
            ::close(fd);
    }
};

ObjectStore::ObjectStore(QString root, int rootFd, std::unique_ptr<Lock> lock, bool readOnly)
    : m_root(std::move(root)), m_rootFd(rootFd), m_lock(std::move(lock)), m_readOnly(readOnly)
{
}

ObjectStore::ObjectStore(ObjectStore &&other) noexcept
    : m_root(std::move(other.m_root)), m_rootFd(std::exchange(other.m_rootFd, -1)), m_lock(std::move(other.m_lock)),
      m_readOnly(other.m_readOnly)
{
}

ObjectStore &ObjectStore::operator=(ObjectStore &&other) noexcept
{
    if (this != &other) {
        if (m_rootFd >= 0)
            ::close(m_rootFd);
        m_root = std::move(other.m_root);
        m_rootFd = std::exchange(other.m_rootFd, -1);
        m_lock = std::move(other.m_lock);
        m_readOnly = other.m_readOnly;
    }
    return *this;
}

ObjectStore::~ObjectStore()
{
    // The lock goes first, then the handle.
    m_lock.reset();
    if (m_rootFd >= 0)
        ::close(m_rootFd);
}

Result<ObjectStore> ObjectStore::open(const QString &root)
{
    return openWith(root, false);
}

Result<ObjectStore> ObjectStore::openReadOnly(const QString &root)
{
    return openWith(root, true);
}

Result<ObjectStore> ObjectStore::openWith(const QString &root, bool readOnly)
{
    if (root.isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("store: no directory given"));
    const QString absolute = QDir::cleanPath(QDir(root).absolutePath());
    if (const Status allowed = checkNotHomeOrRoot(absolute, QStringLiteral("store")); !allowed)
        return allowed.error();
    const QFileInfo info(absolute);
    if (!info.exists() && !info.isSymLink()) {
        if (readOnly)
            return ObjectStore(absolute, -1, nullptr, true);
        // The parents are the user's choice; the store itself is new.
        if (!QDir().mkpath(info.absolutePath()))
            return fileError(QStringLiteral("cannot create %1").arg(info.absolutePath()));
        if (::mkdir(QFile::encodeName(absolute).constData(), 0755) != 0 && errno != EEXIST)
            return fileError(QStringLiteral("cannot create %1: %2").arg(absolute, errnoText()));
    }
    // The root as the user named it (a link there is their choice); every
    // step below goes through this handle.
    auto rootFd = fs::openDirectory(absolute);
    if (!rootFd)
        return rootFd.error().within(QStringLiteral("store"));
    const auto recognised = recognise(rootFd->get(), absolute);
    if (!recognised)
        return recognised.error();
    if (readOnly) {
        const int fd = ::fcntl(rootFd->get(), F_DUPFD_CLOEXEC, 0);
        if (fd < 0)
            return fileError(QStringLiteral("cannot open %1: %2").arg(absolute, errnoText()));
        return ObjectStore(absolute, fd, nullptr, true);
    }

    // The marker first: until it is there, nothing in the directory is
    // created or changed (the lock file of an earlier store is rewritten
    // only after it), and a kill before it leaves at most a part file the
    // next open takes up again.
    if (*recognised != Recognised::Marked)
        if (const Status marked = writeMarker(rootFd->get(), absolute); !marked)
            return marked.error();

    // Held as long as the store is open, however long an install takes;
    // only the end of the owning process frees it.
    auto lock = std::make_unique<Lock>();
    lock->fd = ::openat(rootFd->get(), lockName, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (lock->fd < 0)
        return fileError(QStringLiteral("cannot open %1/lock: %2").arg(absolute, errnoText()));
    struct stat lockStatus{};
    if (::fstat(lock->fd, &lockStatus) != 0 || !S_ISREG(lockStatus.st_mode))
        return makeError(ErrorKind::Unsupported, QStringLiteral("store: %1/lock is not a regular file").arg(absolute));
    if (::flock(lock->fd, LOCK_EX | LOCK_NB) != 0) {
        const bool busy = errno == EWOULDBLOCK;
        char owner[32] = {};
        const ssize_t got = ::pread(lock->fd, owner, sizeof owner - 1, 0);
        const QByteArray pid = got > 0 ? QByteArray(owner, got).trimmed() : QByteArray("?");
        if (!busy)
            return fileError(QStringLiteral("cannot lock %1/lock").arg(absolute));
        return makeError(ErrorKind::Ambiguous, QStringLiteral("store: %1 is in use by process %2").arg(absolute, QString::fromLatin1(pid)));
    }
    const QByteArray pid = QByteArray::number(qint64(::getpid())) + '\n';
    if (::ftruncate(lock->fd, 0) != 0 || ::pwrite(lock->fd, pid.constData(), std::size_t(pid.size()), 0) != pid.size())
        return fileError(QStringLiteral("cannot write %1/lock").arg(absolute));
    // Under the lock; a part another open is writing at this moment is
    // removed too, which that open then reads as the marker being there.
    removeMarkerParts(rootFd->get(), absolute);
    for (const StoreArea area : allAreas)
        if (const Status made = ensureArea(rootFd->get(), areaName(area), absolute); !made)
            return made.error();
    if (const Status made = ensureArea(rootFd->get(), temporaryDirectory, absolute); !made)
        return made.error();
    // Whatever is in tmp/ was being written when its process ended.
    auto tmp = fs::openDirectoryBeneath(rootFd->get(), QLatin1String(temporaryDirectory), absolute + QLatin1String("/tmp"));
    if (!tmp)
        return tmp.error().within(QStringLiteral("store"));
    if (const Status cleared = fs::removeContentsAt(tmp->get(), absolute + QLatin1String("/tmp")); !cleared)
        return cleared.error().within(QStringLiteral("store"));
    const int fd = ::fcntl(rootFd->get(), F_DUPFD_CLOEXEC, 0);
    if (fd < 0)
        return fileError(QStringLiteral("cannot open %1: %2").arg(absolute, errnoText()));
    return ObjectStore(absolute, fd, std::move(lock), false);
}

Status ObjectStore::refuseReadOnly(const QString &what) const
{
    return makeError(ErrorKind::Unsupported, QStringLiteral("store: %1 is open read-only; cannot %2").arg(m_root, what));
}

QString ObjectStore::pathOf(StoreArea area, const Md5 &key) const
{
    const auto [directory, name] = placeOf(area, key);
    return m_root + u'/' + directory + u'/' + name;
}

int ObjectStore::openObject(StoreArea area, const Md5 &key, int flags) const
{
    if (m_rootFd < 0) {
        errno = ENOENT;
        return -1;
    }
    const auto [directory, name] = placeOf(area, key);
    return fs::openBeneath(m_rootFd, QFile::encodeName(directory + u'/' + name), flags);
}

bool ObjectStore::contains(StoreArea area, const Md5 &key) const
{
    const fs::Fd fd(openObject(area, key, O_PATH));
    struct stat status{};
    return fd.valid() && ::fstat(fd.get(), &status) == 0 && S_ISREG(status.st_mode);
}

Result<QByteArray> ObjectStore::read(StoreArea area, const Md5 &key, qint64 maxSize) const
{
    const QString path = pathOf(area, key);
    const int fd = openObject(area, key, O_RDONLY);
    if (fd < 0)
        return missing(QStringLiteral("%1 %2 is not in the store").arg(storeAreaName(area), toHex(key)));
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return fileError(QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode))
        return missing(QStringLiteral("%1 %2 is not in the store").arg(storeAreaName(area), toHex(key)));
    if (status.st_size > maxSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("store: %1 is larger than %2 bytes").arg(path).arg(maxSize));
    QByteArray data = file.read(maxSize + 1);
    if (data.size() > maxSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("store: %1 is larger than %2 bytes").arg(path).arg(maxSize));
    return data;
}

Result<Md5> ObjectStore::hashContent(const Md5 &key) const
{
    const int fd = openObject(StoreArea::Content, key, O_RDONLY);
    if (fd < 0)
        return missing(QStringLiteral("content %1 is not in the store").arg(toHex(key)));
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return fileError(QStringLiteral("cannot read %1").arg(pathOf(StoreArea::Content, key)));
    }
    QCryptographicHash hash(QCryptographicHash::Md5);
    if (!hash.addData(&file))
        return fileError(QStringLiteral("cannot read %1").arg(pathOf(StoreArea::Content, key)));
    return digestToMd5(hash.result());
}

Status proveObject(StoreArea area, const Md5 &key, QByteArrayView bytes)
{
    switch (area) {
    case StoreArea::Content:
    case StoreArea::Config: {
        const Md5 actual = md5Of(bytes);
        if (actual != key)
            return makeError(ErrorKind::Mismatch, QStringLiteral("store: the MD5 %1 is not the key %2").arg(toHex(actual), toHex(key)));
        return {};
    }
    case StoreArea::Encoded: {
        // The header's MD5 is the key and covers every chunk's MD5; decoding
        // once (into nothing) also proves the modes and zlib streams.
        DiscardSink nothing;
        const auto decoded = decodeBlteStreamed(bytes, BlteExpected{key, {}, {}, {}}, nothing);
        if (!decoded)
            return decoded.error().within(QStringLiteral("store"));
        return {};
    }
    case StoreArea::Index: {
        // An archive's index, or the loose-object index (no offset field).
        if (indexOffsetBytes(bytes) == quint8(0)) {
            const auto loose = parseFileIndex(bytes, key);
            if (!loose)
                return loose.error().within(QStringLiteral("store"));
            return {};
        }
        const auto index = parseArchiveIndex(bytes, key);
        if (!index)
            return index.error().within(QStringLiteral("store"));
        return {};
    }
    }
    return makeError(ErrorKind::Unsupported, QStringLiteral("store: unknown area"));
}

Result<int> ObjectStore::createTemporary(QString &name) const
{
    auto tmp = fs::openDirectoryBeneath(m_rootFd, QLatin1String(temporaryDirectory), m_root + QLatin1String("/tmp"));
    if (!tmp)
        return tmp.error().within(QStringLiteral("store"));
    for (int tries = 0; tries < 16; ++tries) {
        name = QStringLiteral("%1.part").arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0'));
        const int fd = ::openat(tmp->get(), QFile::encodeName(name).constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd >= 0)
            return fd;
        if (errno != EEXIST)
            return fileError(QStringLiteral("cannot create %1/tmp/%2: %3").arg(m_root, name, errnoText()));
    }
    return fileError(QStringLiteral("cannot find a free temporary name in %1/tmp").arg(m_root));
}

Status ObjectStore::put(StoreArea area, const Md5 &key, QByteArrayView bytes)
{
    if (m_readOnly)
        return refuseReadOnly(QStringLiteral("store %1 %2").arg(storeAreaName(area), toHex(key)));
    if (const Status proven = proveObject(area, key, bytes); !proven)
        return proven;
    if (contains(area, key))
        return {};
    QString temporary;
    const auto fd = createTemporary(temporary);
    if (!fd)
        return fd.error();
    // Already proven; the writer checks the MD5 again only for content and
    // configs, whose key is the MD5 of the bytes.
    const auto [directory, name] = placeOf(area, key);
    StoreWriter writer(m_rootFd, temporary, directory, name, pathOf(area, key), key, quint64(bytes.size()), *fd);
    writer.m_checkMd5 = area == StoreArea::Content || area == StoreArea::Config;
    writer.m_syncDirectory = true;
    if (const Status written = writer.write(bytes); !written)
        return written;
    return writer.commit();
}

Result<std::unique_ptr<StoreWriter>> ObjectStore::beginContent(const Md5 &key, std::optional<quint64> size)
{
    if (m_readOnly)
        return refuseReadOnly(QStringLiteral("store content %1").arg(toHex(key))).error();
    QString temporary;
    const auto fd = createTemporary(temporary);
    if (!fd)
        return fd.error();
    const auto [directory, name] = placeOf(StoreArea::Content, key);
    return std::unique_ptr<StoreWriter>(new StoreWriter(m_rootFd, temporary, directory, name, pathOf(StoreArea::Content, key), key, size, *fd));
}

Status ObjectStore::sync()
{
    if (m_readOnly)
        return {};
    if (::syncfs(m_rootFd) != 0)
        return fileError(QStringLiteral("cannot flush %1: %2").arg(m_root, errnoText()));
    return {};
}

Status ObjectStore::remove(StoreArea area, const Md5 &key)
{
    if (m_readOnly)
        return refuseReadOnly(QStringLiteral("delete %1 %2").arg(storeAreaName(area), toHex(key)));
    if (!contains(area, key))
        return missing(QStringLiteral("%1 %2 is not in the store").arg(storeAreaName(area), toHex(key)));
    const auto [directory, name] = placeOf(area, key);
    auto parent = fs::openDirectoryBeneath(m_rootFd, directory, directory);
    if (!parent)
        return parent.error().within(QStringLiteral("store"));
    if (::unlinkat(parent->get(), QFile::encodeName(name).constData(), 0) != 0)
        return fileError(QStringLiteral("cannot delete %1: %2").arg(pathOf(area, key), errnoText()));
    return {};
}

Status ObjectStore::moveContent(const Md5 &key, int directory, const QByteArray &name, quint32 mode)
{
    if (m_readOnly)
        return refuseReadOnly(QStringLiteral("move content %1").arg(toHex(key)));
    const auto [from, fromName] = placeOf(StoreArea::Content, key);
    auto parent = fs::openDirectoryBeneath(m_rootFd, from, from);
    if (!parent)
        return parent.error().within(QStringLiteral("store"));
    const QByteArray source = QFile::encodeName(fromName);
    if (::renameat(parent->get(), source.constData(), directory, name.constData()) != 0) {
        if (errno != EXDEV)
            return fileError(QStringLiteral("cannot move %1 to %2: %3").arg(pathOf(StoreArea::Content, key), QFile::decodeName(name), errnoText()));
        // Another file system: a copy under a temporary name, flushed and
        // renamed into place, then the store's object goes.
        const fs::Fd in(::openat(parent->get(), source.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        if (!in.valid())
            return fileError(QStringLiteral("cannot read %1: %2").arg(pathOf(StoreArea::Content, key), errnoText()));
        const QByteArray part = name + ".tavern-part";
        ::unlinkat(directory, part.constData(), 0);
        fs::Fd out(::openat(directory, part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (!out.valid())
            return fileError(QStringLiteral("cannot create %1: %2").arg(QFile::decodeName(part), errnoText()));
        QByteArray buffer(1 << 20, Qt::Uninitialized);
        for (;;) {
            const ssize_t got = ::read(in.get(), buffer.data(), std::size_t(buffer.size()));
            if (got < 0 && errno == EINTR)
                continue;
            if (got < 0 || (got > 0 && !writeAll(out.get(), QByteArrayView(buffer.constData(), got)))) {
                ::unlinkat(directory, part.constData(), 0);
                return fileError(QStringLiteral("cannot copy %1: %2").arg(pathOf(StoreArea::Content, key), errnoText()));
            }
            if (got == 0)
                break;
        }
        if (::fsync(out.get()) != 0 || ::renameat(directory, part.constData(), directory, name.constData()) != 0) {
            ::unlinkat(directory, part.constData(), 0);
            return fileError(QStringLiteral("cannot place %1: %2").arg(QFile::decodeName(name), errnoText()));
        }
        ::unlinkat(parent->get(), source.constData(), 0);
    }
    const fs::Fd placed(::openat(directory, name.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!placed.valid() || ::fchmod(placed.get(), mode_t(mode)) != 0)
        return fileError(QStringLiteral("cannot set the mode of %1: %2").arg(QFile::decodeName(name), errnoText()));
    return {};
}

Result<StoreUsage> ObjectStore::usage() const
{
    StoreUsage usage;
    if (m_rootFd < 0)
        return usage;
    const auto found = scan(m_rootFd);
    if (!found)
        return found.error();
    for (const Found &entry : *found) {
        if (entry.key)
            add(usageOf(usage, entry.area), entry.size);
        else
            add(usage.strays, entry.size);
    }
    if (auto tmp = fs::openDirectoryBeneath(m_rootFd, QLatin1String(temporaryDirectory), QLatin1String(temporaryDirectory))) {
        if (const auto names = fs::namesIn(tmp->get(), QLatin1String(temporaryDirectory)))
            for (const QByteArray &name : *names) {
                struct stat status{};
                if (fs::statAt(tmp->get(), name, status))
                    add(usage.temporary, S_ISREG(status.st_mode) ? qint64(status.st_size) : 0);
            }
    }
    return usage;
}

Result<PruneReport> ObjectStore::prune(const StoreKeep &keep)
{
    if (m_readOnly)
        return refuseReadOnly(QStringLiteral("prune")).error();
    const bool keepAllMetadata = keep.buildConfigs.isEmpty() && keep.cdnConfigs.isEmpty();
    QSet<QString> keepConfig, keepEncoded, keepIndex;
    // Everything to keep is worked out before anything is deleted, so a
    // missing or broken config deletes nothing.
    for (const Md5 &key : keep.buildConfigs) {
        const auto body = read(StoreArea::Config, key);
        if (!body)
            return body.error().within(QStringLiteral("prune: build config %1").arg(toHex(key)));
        const auto config = parseBuildConfig(*body);
        if (!config)
            return config.error().within(QStringLiteral("prune: build config %1").arg(toHex(key)));
        keepConfig.insert(toHex(key));
        keepEncoded.insert(toHex(config->encoding.encodingKey));
        if (config->installEncodingKey)
            keepEncoded.insert(toHex(*config->installEncodingKey));
    }
    for (const Md5 &key : keep.cdnConfigs) {
        const auto body = read(StoreArea::Config, key);
        if (!body)
            return body.error().within(QStringLiteral("prune: CDN config %1").arg(toHex(key)));
        const auto config = parseCdnConfig(*body);
        if (!config)
            return config.error().within(QStringLiteral("prune: CDN config %1").arg(toHex(key)));
        keepConfig.insert(toHex(key));
        for (const Md5 &archive : config->archives)
            keepIndex.insert(toHex(archive));
        if (config->fileIndex)
            keepIndex.insert(toHex(*config->fileIndex));
    }
    const auto found = scan(m_rootFd);
    if (!found)
        return found.error();

    PruneReport report;
    QList<QString> failed;
    for (const Found &entry : *found) {
        bool kept = false;
        if (entry.key) {
            const QString hex = toHex(*entry.key);
            switch (entry.area) {
            case StoreArea::Content: kept = false; break;
            case StoreArea::Config: kept = keepAllMetadata || keepConfig.contains(hex); break;
            case StoreArea::Encoded: kept = keepAllMetadata || keepEncoded.contains(hex); break;
            case StoreArea::Index: kept = keepAllMetadata || keepIndex.contains(hex); break;
            }
        }
        StoreUsage &side = kept ? report.kept : report.removed;
        add(entry.key ? usageOf(side, entry.area) : side.strays, entry.size);
        if (kept)
            continue;
        const QString where = m_root + u'/' + entry.directory + u'/' + QFile::decodeName(entry.name);
        auto directory = fs::openDirectoryBeneath(m_rootFd, entry.directory, entry.directory);
        if (!directory || !fs::removeAt(directory->get(), entry.name, where))
            failed.append(where);
    }
    // The fan-out directories of content/ go too; they are made again on
    // the next write.
    auto content = fs::openDirectoryBeneath(m_rootFd, QStringLiteral("content"), QStringLiteral("content"));
    if (!content)
        return content.error().within(QStringLiteral("store"));
    if (const auto names = fs::namesIn(content->get(), QStringLiteral("content")))
        for (const QByteArray &name : *names)
            ::unlinkat(content->get(), name.constData(), AT_REMOVEDIR);
    auto tmp = fs::openDirectoryBeneath(m_rootFd, QLatin1String(temporaryDirectory), QLatin1String(temporaryDirectory));
    if (!tmp)
        return tmp.error().within(QStringLiteral("store"));
    if (const auto names = fs::namesIn(tmp->get(), QLatin1String(temporaryDirectory)))
        for (const QByteArray &name : *names) {
            struct stat status{};
            if (fs::statAt(tmp->get(), name, status))
                add(report.removed.temporary, S_ISREG(status.st_mode) ? qint64(status.st_size) : 0);
        }
    if (const Status cleared = fs::removeContentsAt(tmp->get(), m_root + QLatin1String("/tmp")); !cleared)
        return cleared.error().within(QStringLiteral("store"));
    if (const Status synced = fs::syncHandle(content->get(), m_root + QLatin1String("/content")); !synced)
        return synced.error();
    if (!failed.isEmpty())
        return fileError(QStringLiteral("prune could not delete %1 entries, the first %2").arg(failed.size()).arg(failed.front()));
    return report;
}

Result<VerifyReport> ObjectStore::verify()
{
    if (m_readOnly)
        return refuseReadOnly(QStringLiteral("verify (it deletes what fails)")).error();
    VerifyReport report;
    const auto found = scan(m_rootFd);
    if (!found)
        return found.error();
    for (const Found &entry : *found) {
        if (!entry.key)
            continue;
        ++report.checked;
        bool good = false;
        if (entry.area == StoreArea::Content) {
            const auto md5 = hashContent(*entry.key);
            good = md5 && *md5 == *entry.key;
        } else {
            // Configs, BLTE objects and indexes are small enough to read
            // whole (at most 64 MB).
            const auto bytes = read(entry.area, *entry.key);
            good = bytes && proveObject(entry.area, *entry.key, *bytes);
        }
        if (!good) {
            const QString where = m_root + u'/' + entry.directory + u'/' + QFile::decodeName(entry.name);
            if (auto directory = fs::openDirectoryBeneath(m_rootFd, entry.directory, entry.directory))
                ::unlinkat(directory->get(), entry.name.constData(), 0);
            report.removed.append(where);
        }
    }
    return report;
}

} // namespace tavern
