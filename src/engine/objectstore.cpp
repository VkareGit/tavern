#include "objectstore.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "archiveindex.h"
#include "tactconfig.h"

namespace tavern {

namespace {

constexpr QLatin1StringView temporaryDirectory("tmp");
constexpr StoreArea allAreas[] = {StoreArea::Content, StoreArea::Config, StoreArea::Encoded, StoreArea::Index};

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

// Flushes a directory's entries (a new name, a rename) to the disk.
Status syncDirectory(const QString &path)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return fileError(QStringLiteral("cannot open the directory %1: %2").arg(path, errnoText()));
    const int synced = ::fsync(fd);
    const QString why = synced != 0 ? errnoText() : QString();
    ::close(fd);
    if (synced != 0)
        return fileError(QStringLiteral("cannot flush the directory %1: %2").arg(path, why));
    return {};
}

// Creates `path` if it is missing, and flushes its parent so the new
// directory survives a crash together with what is renamed into it.
Status ensureDirectory(const QString &path)
{
    const QFileInfo info(path);
    if (info.isDir() && !info.isSymLink())
        return {};
    if (info.exists() || info.isSymLink())
        return fileError(QStringLiteral("%1 is in the way of a store directory").arg(path));
    if (::mkdir(QFile::encodeName(path).constData(), 0755) != 0 && errno != EEXIST)
        return fileError(QStringLiteral("cannot create %1: %2").arg(path, errnoText()));
    return syncDirectory(QFileInfo(path).absolutePath());
}

bool isLowerHex(QStringView text)
{
    for (const QChar c : text)
        if (!((c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f')))
            return false;
    return true;
}

// The key an object's file name stands for in `area`, or nullopt when the
// name is not an object's name there.
std::optional<Md5> keyOfName(StoreArea area, QStringView directory, QStringView name)
{
    QStringView hex = name;
    if (area == StoreArea::Index) {
        if (!name.endsWith(u".index"))
            return std::nullopt;
        hex = name.chopped(6);
    }
    if (hex.size() != 32 || !isLowerHex(hex))
        return std::nullopt;
    if (area == StoreArea::Content && directory != hex.first(2))
        return std::nullopt;
    return md5FromHex(hex);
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

struct Found {
    StoreArea area = StoreArea::Content;
    // nullopt for a stray: something in an area that is not an object.
    std::optional<Md5> key;
    QString path;
    qint64 size = 0;
    bool directory = false;
};

// Everything under the four areas, object or not. Symbolic links are never
// followed and never count as objects.
QList<Found> scan(const QString &root)
{
    QList<Found> found;
    for (const StoreArea area : allAreas) {
        const QString base = root + u'/' + storeAreaName(area);
        const auto entries = QDir(base).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        for (const QFileInfo &entry : entries) {
            if (area == StoreArea::Content && entry.isDir() && !entry.isSymLink() && entry.fileName().size() == 2
                && isLowerHex(entry.fileName())) {
                const auto inner = QDir(entry.filePath()).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
                for (const QFileInfo &file : inner) {
                    const bool regular = file.isFile() && !file.isSymLink();
                    found.append(Found{area, regular ? keyOfName(area, entry.fileName(), file.fileName()) : std::nullopt,
                                       file.filePath(), regular ? file.size() : 0, file.isDir() && !file.isSymLink()});
                }
                continue;
            }
            const bool regular = entry.isFile() && !entry.isSymLink();
            found.append(Found{area, regular && area != StoreArea::Content ? keyOfName(area, {}, entry.fileName()) : std::nullopt,
                               entry.filePath(), regular ? entry.size() : 0, entry.isDir() && !entry.isSymLink()});
        }
    }
    return found;
}

bool removePath(const QString &path, bool directory)
{
    if (directory)
        return QDir(path).removeRecursively();
    return QFile::remove(path);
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

// --- StoreWriter ----------------------------------------------------------

StoreWriter::StoreWriter(QString temporary, QString final, Md5 key, std::optional<quint64> size, int fd)
    : m_temporary(std::move(temporary)), m_final(std::move(final)), m_key(key), m_size(size), m_fd(fd)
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
        ::unlink(QFile::encodeName(m_temporary).constData());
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
        return fileError(QStringLiteral("cannot write %1: %2").arg(m_temporary, why));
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
        return fileError(QStringLiteral("cannot flush %1: %2").arg(m_temporary, why));
    }
    ::close(m_fd);
    m_fd = -1;
    const QString directory = QFileInfo(m_final).absolutePath();
    if (const Status made = ensureDirectory(directory); !made) {
        abort();
        return made;
    }
    if (::rename(QFile::encodeName(m_temporary).constData(), QFile::encodeName(m_final).constData()) != 0) {
        const QString why = errnoText();
        abort();
        return fileError(QStringLiteral("cannot rename %1 to %2: %3").arg(m_temporary, m_final, why));
    }
    m_done = true;
    // The rename itself reaches the disk with the next directory flush: here
    // for metadata, at ObjectStore::sync() for content (one flush for many
    // objects; until then a power cut can only lose the name, never leave a
    // name on a half file, because the data was flushed before the rename).
    if (m_syncDirectory)
        return syncDirectory(directory);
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

ObjectStore::ObjectStore(QString root, std::unique_ptr<Lock> lock) : m_root(std::move(root)), m_lock(std::move(lock)) {}
ObjectStore::ObjectStore(ObjectStore &&) noexcept = default;
ObjectStore &ObjectStore::operator=(ObjectStore &&) noexcept = default;
ObjectStore::~ObjectStore() = default;

Result<ObjectStore> ObjectStore::open(const QString &root)
{
    if (root.isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("store: no directory given"));
    const QString absolute = QDir(root).absolutePath();
    if (!QDir().mkpath(absolute))
        return fileError(QStringLiteral("cannot create %1").arg(absolute));
    // Held as long as the store is open, however long an install takes;
    // only the end of the owning process frees it.
    auto lock = std::make_unique<Lock>();
    const QString lockPath = absolute + QLatin1String("/lock");
    lock->fd = ::open(QFile::encodeName(lockPath).constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (lock->fd < 0)
        return fileError(QStringLiteral("cannot open %1").arg(lockPath));
    if (::flock(lock->fd, LOCK_EX | LOCK_NB) != 0) {
        const bool busy = errno == EWOULDBLOCK;
        char owner[32] = {};
        const ssize_t got = ::pread(lock->fd, owner, sizeof owner - 1, 0);
        const QByteArray pid = got > 0 ? QByteArray(owner, got).trimmed() : QByteArray("?");
        if (!busy)
            return fileError(QStringLiteral("cannot lock %1").arg(lockPath));
        return makeError(ErrorKind::Ambiguous, QStringLiteral("store: %1 is in use by process %2").arg(absolute, QString::fromLatin1(pid)));
    }
    const QByteArray pid = QByteArray::number(qint64(::getpid())) + '\n';
    if (::ftruncate(lock->fd, 0) != 0 || ::pwrite(lock->fd, pid.constData(), std::size_t(pid.size()), 0) != pid.size())
        return fileError(QStringLiteral("cannot write %1").arg(lockPath));
    for (const StoreArea area : allAreas)
        if (const Status made = ensureDirectory(absolute + u'/' + storeAreaName(area)); !made)
            return made.error();
    const QString temporary = absolute + u'/' + temporaryDirectory;
    // Whatever is in tmp/ was being written when its process ended.
    if (QFileInfo(temporary).isDir() && !QFileInfo(temporary).isSymLink())
        QDir(temporary).removeRecursively();
    else
        QFile::remove(temporary);
    if (const Status made = ensureDirectory(temporary); !made)
        return made.error();
    return ObjectStore(absolute, std::move(lock));
}

QString ObjectStore::pathOf(StoreArea area, const Md5 &key) const
{
    const QString hex = toHex(key);
    const QString base = m_root + u'/' + storeAreaName(area) + u'/';
    switch (area) {
    case StoreArea::Content: return base + QStringView(hex).first(2) + u'/' + hex;
    case StoreArea::Index: return base + hex + QLatin1String(".index");
    case StoreArea::Config:
    case StoreArea::Encoded: break;
    }
    return base + hex;
}

bool ObjectStore::contains(StoreArea area, const Md5 &key) const
{
    const QFileInfo info(pathOf(area, key));
    return info.isFile() && !info.isSymLink();
}

Result<QByteArray> ObjectStore::read(StoreArea area, const Md5 &key, qint64 maxSize) const
{
    const QString path = pathOf(area, key);
    if (!contains(area, key))
        return missing(QStringLiteral("%1 %2 is not in the store").arg(storeAreaName(area), toHex(key)));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fileError(QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    if (file.size() > maxSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("store: %1 is larger than %2 bytes").arg(path).arg(maxSize));
    QByteArray data = file.read(maxSize + 1);
    if (data.size() > maxSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("store: %1 is larger than %2 bytes").arg(path).arg(maxSize));
    return data;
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
        const auto index = parseArchiveIndex(bytes, key);
        if (!index)
            return index.error().within(QStringLiteral("store"));
        return {};
    }
    }
    return makeError(ErrorKind::Unsupported, QStringLiteral("store: unknown area"));
}

Result<int> ObjectStore::createTemporary(QString &path) const
{
    for (int tries = 0; tries < 16; ++tries) {
        path = QStringLiteral("%1/%2/%3.part")
                   .arg(m_root, temporaryDirectory)
                   .arg(QRandomGenerator::global()->generate64(), 16, 16, QLatin1Char('0'));
        const int fd = ::open(QFile::encodeName(path).constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0)
            return fd;
        if (errno != EEXIST)
            return fileError(QStringLiteral("cannot create %1: %2").arg(path, errnoText()));
    }
    return fileError(QStringLiteral("cannot find a free temporary name in %1/tmp").arg(m_root));
}

Status ObjectStore::put(StoreArea area, const Md5 &key, QByteArrayView bytes)
{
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
    StoreWriter writer(temporary, pathOf(area, key), key, quint64(bytes.size()), *fd);
    writer.m_checkMd5 = area == StoreArea::Content || area == StoreArea::Config;
    writer.m_syncDirectory = true;
    if (const Status written = writer.write(bytes); !written)
        return written;
    return writer.commit();
}

Result<std::unique_ptr<StoreWriter>> ObjectStore::beginContent(const Md5 &key, std::optional<quint64> size)
{
    QString temporary;
    const auto fd = createTemporary(temporary);
    if (!fd)
        return fd.error();
    return std::unique_ptr<StoreWriter>(new StoreWriter(temporary, pathOf(StoreArea::Content, key), key, size, *fd));
}

Status ObjectStore::sync()
{
    const int fd = ::open(QFile::encodeName(m_root).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return fileError(QStringLiteral("cannot open %1: %2").arg(m_root, errnoText()));
    const int synced = ::syncfs(fd);
    const QString why = synced != 0 ? errnoText() : QString();
    ::close(fd);
    if (synced != 0)
        return fileError(QStringLiteral("cannot flush %1: %2").arg(m_root, why));
    return {};
}

Status ObjectStore::remove(StoreArea area, const Md5 &key)
{
    const QString path = pathOf(area, key);
    if (!contains(area, key))
        return missing(QStringLiteral("%1 %2 is not in the store").arg(storeAreaName(area), toHex(key)));
    if (!QFile::remove(path))
        return fileError(QStringLiteral("cannot delete %1").arg(path));
    return {};
}

Result<StoreUsage> ObjectStore::usage() const
{
    StoreUsage usage;
    for (const Found &found : scan(m_root)) {
        if (found.key)
            add(usageOf(usage, found.area), found.size);
        else
            add(usage.strays, found.size);
    }
    QDirIterator temporary(m_root + u'/' + temporaryDirectory, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (temporary.hasNext()) {
        temporary.next();
        add(usage.temporary, temporary.fileInfo().size());
    }
    return usage;
}

Result<PruneReport> ObjectStore::prune(const StoreKeep &keep)
{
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
    }

    PruneReport report;
    QList<QString> failed;
    for (const Found &found : scan(m_root)) {
        bool kept = false;
        if (found.key) {
            const QString hex = toHex(*found.key);
            switch (found.area) {
            case StoreArea::Content: kept = false; break;
            case StoreArea::Config: kept = keepAllMetadata || keepConfig.contains(hex); break;
            case StoreArea::Encoded: kept = keepAllMetadata || keepEncoded.contains(hex); break;
            case StoreArea::Index: kept = keepAllMetadata || keepIndex.contains(hex); break;
            }
        }
        StoreUsage &side = kept ? report.kept : report.removed;
        add(found.key ? usageOf(side, found.area) : side.strays, found.size);
        if (!kept && !removePath(found.path, found.directory))
            failed.append(found.path);
    }
    // The fan-out directories of content/ go too; they are made again on
    // the next write.
    const auto fanOut = QDir(m_root + QLatin1String("/content")).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &directory : fanOut)
        QDir().rmdir(directory.filePath());
    const QString temporary = m_root + u'/' + temporaryDirectory;
    QDirIterator leftovers(temporary, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (leftovers.hasNext()) {
        leftovers.next();
        add(report.removed.temporary, leftovers.fileInfo().size());
    }
    QDir(temporary).removeRecursively();
    if (const Status made = ensureDirectory(temporary); !made)
        return made.error();
    if (const Status synced = syncDirectory(m_root + QLatin1String("/content")); !synced)
        return synced.error();
    if (!failed.isEmpty())
        return fileError(QStringLiteral("prune could not delete %1 entries, the first %2").arg(failed.size()).arg(failed.front()));
    return report;
}

Result<VerifyReport> ObjectStore::verify()
{
    VerifyReport report;
    for (const Found &found : scan(m_root)) {
        if (!found.key)
            continue;
        ++report.checked;
        bool good = false;
        if (found.area == StoreArea::Content || found.area == StoreArea::Config) {
            // Hashed in pieces: a content object may be hundreds of MB.
            QFile file(found.path);
            if (file.open(QIODevice::ReadOnly)) {
                QCryptographicHash hash(QCryptographicHash::Md5);
                good = hash.addData(&file) && digestToMd5(hash.result()) == *found.key;
            }
        } else {
            const auto bytes = read(found.area, *found.key);
            good = bytes && proveObject(found.area, *found.key, *bytes);
        }
        if (!good) {
            QFile::remove(found.path);
            report.removed.append(found.path);
        }
    }
    return report;
}

} // namespace tavern
