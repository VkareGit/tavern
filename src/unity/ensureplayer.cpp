// SPDX-License-Identifier: GPL-3.0-or-later
#include "ensureplayer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QRandomGenerator>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dirhandle.h"
#include "downloader.h"
#include "fetch.h"
#include "monoconfig.h"
#include "playerfiles.h"
#include "unityversion.h"

namespace tavern::unity {

namespace {

constexpr int markerFormat = 1;
constexpr qint64 maxMarkerBytes = 64 * 1024;

Error ioError(const QString &path, const QString &what)
{
    return makeError(ErrorKind::Io, QStringLiteral("%1: %2").arg(path, what));
}

QString errnoText() { return QString::fromLocal8Bit(std::strerror(errno)); }

void say(const EnsureOptions &options, const QString &line)
{
    if (options.log)
        options.log(line);
}

Status checkpointAt(const EnsureOptions &options, QStringView point)
{
    return options.checkpoint ? options.checkpoint(point) : Status{};
}

// Step 7: <cache>/unity-player and everything in it; a warning, or empty.
// Through a handle on the cache directory, which must be a real directory:
// a link at the cache or anywhere in it is removed as a link, never
// followed into the directory it names, so nothing outside the cache is
// ever removed.
QString removePlayerCache(const QString &cacheDir)
{
    struct stat status{};
    if (::lstat(QFile::encodeName(cacheDir).constData(), &status) != 0)
        return {};
    if (!S_ISDIR(status.st_mode))
        return QStringLiteral("%1 is not a directory; its player cache was left alone").arg(cacheDir);
    auto cache = fs::openDirectory(cacheDir, true);
    if (!cache)
        return cache.error().message;
    if (const Status removed = fs::removeAt(cache->get(), playerCacheDirName, QDir(cacheDir).filePath(QLatin1String(playerCacheDirName)));
        !removed)
        return QStringLiteral("could not remove the player cache: ") + removed.error().message;
    return {};
}

EnsureOutcome failed(Error error, net::NetError network = net::NetError::None)
{
    EnsureOutcome outcome;
    outcome.error = std::move(error);
    outcome.network = network;
    return outcome;
}

Error cancelledError()
{
    return makeError(ErrorKind::NotFound, QStringLiteral("cancelled"));
}

// Downloader wants a base URL and a path below it.
struct Endpoint {
    QUrl base;
    QString path;
};

Endpoint endpointOf(const QUrl &url)
{
    QUrl base;
    base.setScheme(url.scheme());
    base.setHost(url.host());
    base.setPort(url.port());
    QString path = url.path(QUrl::FullyEncoded);
    if (url.hasQuery())
        path += QLatin1Char('?') + url.query(QUrl::FullyEncoded);
    return {base, path};
}

Error netError(const net::Outcome &outcome, const QString &what)
{
    ErrorKind kind = ErrorKind::NotFound;
    if (outcome.error == net::NetError::TooLarge)
        kind = ErrorKind::TooLarge;
    else if (outcome.error == net::NetError::Mismatch || outcome.error == net::NetError::LengthMismatch)
        kind = ErrorKind::Mismatch;
    else if (outcome.error == net::NetError::Timeout || outcome.error == net::NetError::Stalled || outcome.error == net::NetError::TooSlow
             || outcome.error == net::NetError::Network || outcome.error == net::NetError::ServerError)
        kind = ErrorKind::Network;
    return makeError(kind, QStringLiteral("%1: %2 (%3)").arg(what, outcome.message, net::nameOf(outcome.error)));
}

QString md5Hex(const Md5 &md5) { return toHex(md5); }

// --- marker ---------------------------------------------------------------

QJsonObject markerJson(const PlayerPackage &package, const std::vector<ExtractedFile> &files)
{
    QJsonArray list;
    for (const ExtractedFile &file : files)
        list.append(QJsonObject{{QStringLiteral("path"), file.target},
                                {QStringLiteral("size"), double(file.size)},
                                {QStringLiteral("md5"), md5Hex(file.md5)},
                                {QStringLiteral("mode"), QString::number(file.mode, 8)}});
    return QJsonObject{{QStringLiteral("format"), markerFormat},
                       {QStringLiteral("version"), package.version},
                       {QStringLiteral("revision"), package.revision},
                       {QStringLiteral("package"), package.url.toString()},
                       {QStringLiteral("packageMd5"), md5Hex(package.md5)},
                       {QStringLiteral("files"), list}};
}

// The set of targets the marker must list: exactly the six, no more.
// Mono's config as the package shipped it: the file with Tavern's dllmap
// block taken out. `present` is false for every other file.
struct FileForm {
    bool present = false;
    qint64 size = 0;
    Md5 md5{};
    // The file as it is, block and all.
    qint64 rawSize = 0;
    Md5 rawMd5{};
};

Result<FileForm> configWithoutBlock(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::NotFound, QStringLiteral("%1: %2").arg(path, file.errorString()));
    constexpr qint64 maxConfigBytes = 1024 * 1024;
    if (file.size() > maxConfigBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("%1 is larger than %2 bytes").arg(path).arg(maxConfigBytes));
    const QByteArray bytes = file.read(maxConfigBytes);
    const auto original = withoutDllmapBlock(bytes);
    if (!original)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 has a stand-in block without its end marker").arg(path));
    return FileForm{true, original->size(), md5Of(*original), bytes.size(), md5Of(bytes)};
}

bool isPlayerTarget(const QString &path)
{
    for (const PlayerFile &file : playerFiles)
        if (path == QLatin1String(file.target))
            return true;
    return false;
}

// --- download ---------------------------------------------------------------

QString packageFileName(const PlayerPackage &package)
{
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9._-]{1,200}\\.pkg$"));
    const QString name = QFileInfo(package.url.path()).fileName();
    return safe.match(name).hasMatch() ? name : package.version + QStringLiteral(".pkg");
}

// The MD5 and size of the file open at `fd`, read from its start.
Result<std::pair<Md5, qint64>> md5OfDescriptor(int fd, const QString &where)
{
    QCryptographicHash hash(QCryptographicHash::Md5);
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    qint64 offset = 0;
    for (;;) {
        const ssize_t got = ::pread(fd, buffer.data(), std::size_t(buffer.size()), off_t(offset));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0)
            return ioError(where, QStringLiteral("cannot read: ") + errnoText());
        if (got == 0)
            break;
        hash.addData(QByteArrayView(buffer.constData(), got));
        offset += got;
    }
    const QByteArray digest = hash.result();
    Md5 md5{};
    std::copy(digest.cbegin(), digest.cend(), md5.begin());
    return std::pair{md5, offset};
}

// Whether the file open at `fd` is the download's alone:
// a regular file of this user with no other name, so writing to it changes
// no file of anyone else's.
bool ownPart(int fd)
{
    struct stat status{};
    return ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_nlink == 1 && status.st_uid == ::geteuid();
}

// Appends `body` to the .part file open at `fd` and syncs it, so a crash
// after this point never loses or garbles the bytes counted as done.
Status appendPart(int fd, const QString &part, const QByteArray &body)
{
    if (!ownPart(fd))
        return ioError(part, QStringLiteral("got a second name during the download; nothing more is written to it"));
    const char *data = body.constData();
    qsizetype left = body.size();
    while (left > 0) {
        const ssize_t done = ::write(fd, data, std::size_t(left));
        if (done < 0 && errno == EINTR)
            continue;
        if (done <= 0)
            return ioError(part, QStringLiteral("cannot append: ") + errnoText());
        data += done;
        left -= done;
    }
    if (::fsync(fd) != 0)
        return ioError(part, QStringLiteral("cannot append: ") + errnoText());
    return {};
}

// The whole package, for a server without ranges, into the .part file open
// at `fd` (from its start on every attempt) instead of a file the download
// layer would open by its name.
class PartSink final : public net::BodySink {
public:
    explicit PartSink(int fd) : m_fd(fd) {}
    net::NetError begin(QString &message) override
    {
        if (!ownPart(m_fd)) {
            message = QStringLiteral("the package's .part file got a second name; nothing more is written to it");
            return net::NetError::FileError;
        }
        return truncate(message);
    }
    net::NetError write(QByteArrayView bytes, QString &message) override
    {
        const char *data = bytes.data();
        qsizetype left = bytes.size();
        while (left > 0) {
            const ssize_t done = ::write(m_fd, data, std::size_t(left));
            if (done < 0 && errno == EINTR)
                continue;
            if (done <= 0) {
                message = QStringLiteral("cannot write the package: ") + errnoText();
                return net::NetError::FileError;
            }
            data += done;
            left -= done;
        }
        return net::NetError::None;
    }
    net::NetError end(QString &message) override
    {
        if (::fsync(m_fd) != 0) {
            message = QStringLiteral("cannot write the package: ") + errnoText();
            return net::NetError::FileError;
        }
        return net::NetError::None;
    }
    void abort() override
    {
        QString ignored;
        truncate(ignored);
    }

private:
    net::NetError truncate(QString &message)
    {
        if (::ftruncate(m_fd, 0) != 0) {
            message = QStringLiteral("cannot write the package: ") + errnoText();
            return net::NetError::FileError;
        }
        return net::NetError::None;
    }
    int m_fd;
};

// The complete, verified package: its path, for the messages, and the
// descriptor it was hashed through, which the extraction reads (a package
// replaced at the name after the check cannot supply
// other bytes). A failure of the download layer also sets `network` to its
// kind.
//
// The .part file is the download's own: a resume
// appends only to a regular file of this user that has no other name; any
// other file there loses that name (unlinked, so a file it shares its bytes
// with is not touched) and the download starts in a new file made with
// O_EXCL.
//
// Every file below the cache is reached through the handle on the
// package's directory that makeDirectoriesBeneath checked, kept for the
// whole download: the finished package and the .part
// file are opened without following a link, a link or anything but a
// regular file at either name is removed as itself (never what it names),
// and the bytes are appended to, hashed from and renamed by that handle.
struct VerifiedPackage {
    QString path;
    fs::Fd fd;
};

Result<VerifiedPackage> obtainPackage(const PlayerPackage &package, const QString &cacheDir, const EnsureOptions &options,
                                      EnsureReport &report, net::NetError &network)
{
    const QString dir = QDir(cacheDir).filePath(QLatin1String(playerCacheDirName) + QLatin1Char('/') + package.version);
    // The cache directory is made if missing, and everything below it
    // through a handle on it: no link anywhere on the way.
    if (::mkdir(QFile::encodeName(cacheDir).constData(), 0755) != 0 && errno != EEXIST)
        return ioError(cacheDir, QStringLiteral("cannot create the cache directory: ") + errnoText());
    auto cache = fs::openDirectory(cacheDir, true);
    if (!cache)
        return cache.error();
    auto made = fs::makeDirectoriesBeneath(cache->get(), QLatin1String(playerCacheDirName) + QLatin1Char('/') + package.version, dir);
    if (!made)
        return made.error();
    const int here = made->get();
    const QByteArray finalName = QFile::encodeName(packageFileName(package));
    const QByteArray partName = finalName + ".part";
    const QString finalPath = dir + QLatin1Char('/') + QFile::decodeName(finalName);
    const QString part = finalPath + QStringLiteral(".part");

    struct stat status{};
    if (fs::statAt(here, finalName, status)) {
        if (S_ISREG(status.st_mode)) {
            fs::Fd cached(fs::openBeneath(here, finalName, O_RDONLY));
            if (cached.valid()) {
                auto md5 = md5OfDescriptor(cached.get(), finalPath);
                if (md5 && md5->first == package.md5 && md5->second == package.size) {
                    say(options, QStringLiteral("using the package already downloaded: %1").arg(finalPath));
                    report.cacheReused = true;
                    return VerifiedPackage{finalPath, std::move(cached)};
                }
            }
        }
        say(options, QStringLiteral("the cached package does not match, downloading it again"));
        if (const Status removed = fs::removeAt(here, finalName, finalPath); !removed)
            return removed.error();
    }

    qint64 done = 0;
    fs::Fd partFd;
    if (fs::statAt(here, partName, status)) {
        const bool own = S_ISREG(status.st_mode) && status.st_nlink == 1 && status.st_uid == ::geteuid() && status.st_size <= package.size;
        if (own)
            done = qint64(status.st_size);
        if (own && done > 0) {
            // Opened without following a link, appended to through this
            // descriptor only, and still the file looked at.
            partFd = fs::Fd(fs::openBeneath(here, partName, O_RDWR | O_APPEND));
            struct stat opened{};
            if (!partFd.valid() || ::fstat(partFd.get(), &opened) != 0 || opened.st_ino != status.st_ino || opened.st_dev != status.st_dev
                || qint64(opened.st_size) != done || !ownPart(partFd.get())) {
                partFd.reset();
                done = 0;
            }
        }
        if (!partFd.valid()) {
            if (S_ISREG(status.st_mode) && status.st_nlink > 1)
                say(options, QStringLiteral("%1 is also another file's name; the download starts again in a file of its own").arg(part));
            if (const Status removed = fs::removeAt(here, partName, part); !removed)
                return removed.error();
        }
    }
    if (!partFd.valid()) {
        partFd = fs::Fd(fs::openBeneath(here, partName, O_RDWR | O_CREAT | O_EXCL | O_APPEND, 0644));
        if (!partFd.valid())
            return errno == EEXIST ? ioError(part, QStringLiteral("appeared while the download started")) : fs::refusedPath(part, errno);
        done = 0;
    }
    if (done > 0) {
        report.resumed = true;
        say(options, QStringLiteral("resuming the download at %1 of %2 bytes").arg(done).arg(package.size));
    }

    const Endpoint endpoint = endpointOf(package.url);
    net::Downloader downloader({endpoint.base}, options.network);
    const CancelSubscription stop(options.cancel, [&downloader] { downloader.cancelAll(); });
    if (options.progress) {
        options.progress(done, package.size);
        QObject::connect(&downloader, &net::Downloader::progress, &downloader,
                         [&options, &done, &package](net::RequestId, qint64 received, qint64) {
                             options.progress(std::min(done + received, package.size), package.size);
                         });
    }
    const qint64 step = std::clamp<qint64>(options.rangeBytes, 1, options.network.maxMemoryBytes);
    while (done < package.size) {
        if (isCancelled(options.cancel)) {
            network = net::NetError::Cancelled;
            return cancelledError();
        }
        const qint64 length = std::min(step, package.size - done);
        net::Request request;
        request.path = endpoint.path;
        request.range = net::ByteRange{done, length};
        request.maxBytes = length;
        const net::Outcome outcome = net::fetch(downloader, request);
        if (outcome.error == net::NetError::RangeNotSatisfied && done == 0) {
            // A server that does not do ranges: one whole request, checked
            // for size and MD5 by the download layer itself.
            say(options, QStringLiteral("the server does not answer byte ranges, downloading the package whole"));
            net::Request whole;
            whole.path = endpoint.path;
            whole.expectedSize = package.size;
            whole.expectedMd5 = package.md5;
            whole.sink = std::make_shared<PartSink>(partFd.get());
            whole.maxBytes = package.size;
            const net::Outcome result = net::fetch(downloader, whole);
            if (!result.ok()) {
                network = result.error;
                return netError(result, QStringLiteral("downloading the Unity package"));
            }
            report.bytesDownloaded += result.size;
            done = package.size;
            break;
        }
        if (!outcome.ok()) {
            network = outcome.error;
            return netError(outcome, QStringLiteral("downloading the Unity package at byte %1").arg(done));
        }
        if (outcome.body.size() != length)
            return makeError(ErrorKind::Mismatch, QStringLiteral("a range of %1 bytes came back with %2").arg(length).arg(outcome.body.size()));
        const Status appended = appendPart(partFd.get(), part, outcome.body);
        if (!appended)
            return appended.error();
        done += length;
        report.bytesDownloaded += length;
        if (options.progress)
            options.progress(done, package.size);
        say(options, QStringLiteral("downloaded %1 of %2 bytes").arg(done).arg(package.size));
    }

    auto md5 = md5OfDescriptor(partFd.get(), part);
    if (!md5)
        return md5.error();
    if (md5->second != package.size || md5->first != package.md5) {
        partFd.reset();
        ::unlinkat(here, partName.constData(), 0);
        return makeError(ErrorKind::Mismatch, QStringLiteral("the downloaded package has MD5 %1, the release API says %2; "
                                                             "it was deleted")
                                                  .arg(md5Hex(md5->first), md5Hex(package.md5)));
    }
    // The name still holds the file just hashed.
    struct stat named{};
    if (::fstat(partFd.get(), &status) != 0 || !fs::statAt(here, partName, named) || named.st_dev != status.st_dev
        || named.st_ino != status.st_ino)
        return ioError(part, QStringLiteral("was replaced during the download"));
    if (::renameat(here, partName.constData(), here, finalName.constData()) != 0)
        return ioError(finalPath, QStringLiteral("cannot rename the finished download: ") + errnoText());
    return VerifiedPackage{finalPath, std::move(partFd)};
}

// --- install ----------------------------------------------------------------

Status installFiles(int game, const QString &gameDir, int staging, const PlayerPackage &package, const std::vector<ExtractedFile> &files)
{
    // Every target is reached through the handle on the game directory, and
    // every staged file through the handle on the staging directory, so a
    // link anywhere in a target's directories stops the install instead of
    // redirecting it, and a directory swapped in under either name is not
    // touched.
    const QString marker = QDir(gameDir).filePath(QLatin1String(playerMarkerName));
    // The marker goes first: from here until the new one is written, the
    // install is not trusted.
    if (::unlinkat(game, playerMarkerName, 0) != 0 && errno != ENOENT)
        return ioError(marker, QStringLiteral("cannot remove the old marker: ") + errnoText());
    std::vector<fs::Fd> directories;
    for (const ExtractedFile &file : files) {
        const auto [parent, name] = fs::splitLast(file.target);
        const QString target = QDir(gameDir).filePath(file.target);
        auto directory = fs::makeDirectoriesBeneath(game, parent, QDir(gameDir).filePath(parent));
        if (!directory)
            return directory.error();
        struct stat existing{};
        if (fs::statAt(directory->get(), name, existing) && S_ISDIR(existing.st_mode))
            return ioError(target, QStringLiteral("is a directory, the player file cannot replace it"));
        auto from = fs::openDirectoryBeneath(staging, parent, target);
        if (!from)
            return from.error();
        // renameat(2) replaces the target in one step and never follows a
        // symlink at the target name (it replaces the link itself).
        if (::renameat(from->get(), name.constData(), directory->get(), name.constData()) != 0)
            return ioError(target, QStringLiteral("cannot move the new file into place: ") + errnoText());
        directories.push_back(std::move(*directory));
    }
    for (const fs::Fd &directory : directories)
        if (const Status synced = fs::syncHandle(directory.get(), gameDir); !synced)
            return synced;
    if (const Status written = fs::writeAtomicallyAt(game, playerMarkerName, QJsonDocument(markerJson(package, files)).toJson(), 0644, marker);
        !written)
        return written;
    return fs::syncHandle(game, gameDir);
}

// A staging directory for the extraction, made new beneath the game
// directory's handle with a name of its own (0700, as QTemporaryDir made
// it), and removed with everything in it when it goes out of scope.
class StagingDirectory {
public:
    StagingDirectory(int game, const QString &gameDir) : m_game(game)
    {
        static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        for (int attempt = 0; attempt < 16 && !m_fd.valid(); ++attempt) {
            QByteArray name = ".tavern-unity-staging-";
            for (int i = 0; i < 6; ++i)
                name.append(letters[QRandomGenerator::global()->bounded(int(sizeof letters - 1))]);
            if (::mkdirat(game, name.constData(), 0700) != 0) {
                m_error = errnoText();
                if (errno == EEXIST)
                    continue;
                return;
            }
            m_name = name;
            m_path = QDir(gameDir).filePath(QFile::decodeName(name));
            m_fd = fs::Fd(fs::openBeneath(game, name, O_RDONLY | O_DIRECTORY));
            if (!m_fd.valid())
                m_error = errnoText();
        }
    }
    ~StagingDirectory()
    {
        m_fd.reset();
        if (!m_name.isEmpty())
            (void)fs::removeAt(m_game, m_name, m_path);
    }
    StagingDirectory(const StagingDirectory &) = delete;
    StagingDirectory &operator=(const StagingDirectory &) = delete;

    bool valid() const { return m_fd.valid(); }
    int fd() const { return m_fd.get(); }
    const QString &path() const { return m_path; }
    const QString &error() const { return m_error; }

private:
    int m_game = -1;
    QByteArray m_name;
    QString m_path;
    QString m_error;
    fs::Fd m_fd;
};

} // namespace

QString nameOf(EnsureAction action)
{
    switch (action) {
    case EnsureAction::AlreadyInstalled:
        return QStringLiteral("already-installed");
    case EnsureAction::Installed:
        return QStringLiteral("installed");
    case EnsureAction::Replaced:
        return QStringLiteral("replaced");
    case EnsureAction::Repaired:
        return QStringLiteral("repaired");
    }
    return QStringLiteral("unknown");
}

Result<InstalledPlayer> readPlayerMarker(const QString &gameDir)
{
    const QString path = QDir(gameDir).filePath(QLatin1String(playerMarkerName));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::NotFound, QStringLiteral("%1: no marker (%2)").arg(path, file.errorString()));
    if (file.size() > maxMarkerBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("%1: larger than %2 bytes").arg(path).arg(maxMarkerBytes));
    QJsonParseError parseError{};
    const QJsonObject root = QJsonDocument::fromJson(file.read(maxMarkerBytes), &parseError).object();
    if (parseError.error != QJsonParseError::NoError || root.value(QLatin1String("format")).toInt() != markerFormat)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1: not a marker of format %2").arg(path).arg(markerFormat));
    InstalledPlayer installed;
    installed.version = root.value(QLatin1String("version")).toString();
    installed.revision = root.value(QLatin1String("revision")).toString();
    if (!isUnityVersion(installed.version))
        return makeError(ErrorKind::Malformed, QStringLiteral("%1: no valid version").arg(path));
    for (const QJsonValue &value : root.value(QLatin1String("files")).toArray()) {
        const QJsonObject entry = value.toObject();
        ExtractedFile file;
        file.target = entry.value(QLatin1String("path")).toString();
        // A JSON number is a double: only a whole number below 2^53 (each
        // one exact, so no other number in the text reads as it) is a size;
        // it is checked before the conversion, which is undefined for a
        // double past qint64 (review N5).
        const QJsonValue size = entry.value(QLatin1String("size"));
        const double sizeNumber = size.isDouble() ? size.toDouble() : -1.0;
        if (!(sizeNumber >= 0.0 && sizeNumber < 9007199254740992.0 && std::floor(sizeNumber) == sizeNumber))
            return makeError(ErrorKind::Malformed, QStringLiteral("%1: a broken file entry").arg(path));
        file.size = qint64(sizeNumber);
        bool modeOk = false;
        file.mode = entry.value(QLatin1String("mode")).toString().toUInt(&modeOk, 8);
        const auto md5 = md5FromHex(entry.value(QLatin1String("md5")).toString());
        if (!isPlayerTarget(file.target) || file.size < 0 || !modeOk || !md5)
            return makeError(ErrorKind::Malformed, QStringLiteral("%1: a broken file entry").arg(path));
        file.md5 = *md5;
        installed.files.push_back(std::move(file));
    }
    return installed;
}

Status checkInstalledPlayer(const QString &gameDir, const InstalledPlayer &installed)
{
    if (installed.files.size() != playerFiles.size())
        return makeError(ErrorKind::Mismatch, QStringLiteral("the marker lists %1 files, not %2")
                                                  .arg(installed.files.size())
                                                  .arg(playerFiles.size()));
    for (const PlayerFile &wanted : playerFiles) {
        int count = 0;
        for (const ExtractedFile &file : installed.files)
            count += file.target == QLatin1String(wanted.target) ? 1 : 0;
        if (count != 1)
            return makeError(ErrorKind::Mismatch, QStringLiteral("the marker lists %1 %2 times").arg(QLatin1String(wanted.target)).arg(count));
    }
    for (const ExtractedFile &file : installed.files) {
        const QString path = QDir(gameDir).filePath(file.target);
        struct stat status{};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            return makeError(ErrorKind::NotFound, QStringLiteral("%1 is missing").arg(file.target));
        if (!S_ISREG(status.st_mode))
            return makeError(ErrorKind::Mismatch, QStringLiteral("%1 is not a regular file").arg(file.target));
        if ((quint32(status.st_mode) & 07777) != file.mode)
            return makeError(ErrorKind::Mismatch, QStringLiteral("%1 has mode %2, the marker says %3")
                                                      .arg(file.target)
                                                      .arg(quint32(status.st_mode) & 07777, 4, 8, QLatin1Char('0'))
                                                      .arg(file.mode, 4, 8, QLatin1Char('0')));
        // Mono's config counts as the package's when it is, with Tavern's
        // dllmap block taken out (monoconfig.h); a marker of the earlier
        // rule recorded it with the block.
        const auto form = file.target == QLatin1String(monoConfigTarget) ? configWithoutBlock(path) : Result<FileForm>(FileForm{});
        if (!form)
            return form.error();
        const bool asRecorded = form->present && form->rawSize == file.size && form->rawMd5 == file.md5;
        const qint64 size = asRecorded ? file.size : form->present ? form->size : qint64(status.st_size);
        if (size != file.size)
            return makeError(ErrorKind::Mismatch, QStringLiteral("%1 has %2 bytes, the marker says %3").arg(file.target).arg(size).arg(file.size));
        auto md5 = asRecorded ? Result<Md5>(file.md5) : form->present ? Result<Md5>(form->md5) : md5OfFile(path);
        if (!md5)
            return md5.error();
        if (*md5 != file.md5)
            return makeError(ErrorKind::Mismatch, QStringLiteral("%1 has changed (MD5 %2, the marker says %3)")
                                                      .arg(file.target, md5Hex(*md5), md5Hex(file.md5)));
    }
    return {};
}

Status refreshPlayerMarker(const QString &gameDir, const QString &target)
{
    auto game = fs::openDirectory(gameDir);
    if (!game)
        return game.error();
    return refreshPlayerMarkerAt(game->get(), gameDir, target);
}

Status refreshPlayerMarkerAt(int gameFd, const QString &gameDir, const QString &target)
{
    // Read through the handle, written through it.
    const QString root = fs::pinnedPath(gameFd, gameDir);
    const auto shown = [&](const Error &error) {
        Error copy = error;
        copy.message = fs::shownAs(copy.message, root, gameDir);
        return copy;
    };
    const QString path = QDir(gameDir).filePath(QLatin1String(playerMarkerName));
    QFile file(QDir(root).filePath(QLatin1String(playerMarkerName)));
    if (!isPlayerTarget(target))
        return makeError(ErrorKind::NotFound, QStringLiteral("%1 is not a player file").arg(target));
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::NotFound, QStringLiteral("%1: no marker (%2)").arg(path, file.errorString()));
    if (file.size() > maxMarkerBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("%1: larger than %2 bytes").arg(path).arg(maxMarkerBytes));
    QJsonParseError parseError{};
    QJsonObject json = QJsonDocument::fromJson(file.read(maxMarkerBytes), &parseError).object();
    file.close();
    if (parseError.error != QJsonParseError::NoError || json.value(QLatin1String("format")).toInt() != markerFormat)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1: not a marker of format %2").arg(path).arg(markerFormat));
    const QString filePath = QDir(root).filePath(target);
    struct stat status{};
    if (::lstat(QFile::encodeName(filePath).constData(), &status) != 0 || !S_ISREG(status.st_mode))
        return makeError(ErrorKind::NotFound, QStringLiteral("%1 is missing or not a regular file").arg(target));
    const auto form = target == QLatin1String(monoConfigTarget) ? configWithoutBlock(filePath) : Result<FileForm>(FileForm{});
    if (!form)
        return shown(form.error());
    auto md5 = form->present ? Result<Md5>(form->md5) : md5OfFile(filePath);
    if (!md5)
        return shown(md5.error());
    const qint64 size = form->present ? form->size : qint64(status.st_size);
    QJsonArray files = json.value(QLatin1String("files")).toArray();
    bool found = false;
    for (qsizetype i = 0; i < files.size(); ++i) {
        QJsonObject entry = files.at(i).toObject();
        if (entry.value(QLatin1String("path")).toString() != target)
            continue;
        entry.insert(QStringLiteral("size"), double(size));
        entry.insert(QStringLiteral("md5"), md5Hex(*md5));
        entry.insert(QStringLiteral("mode"), QString::number(quint32(status.st_mode) & 07777, 8));
        files.replace(i, entry);
        found = true;
    }
    if (!found)
        return makeError(ErrorKind::NotFound, QStringLiteral("%1: no entry for %2").arg(path, target));
    json.insert(QStringLiteral("files"), files);
    return fs::writeAtomicallyAt(gameFd, playerMarkerName, QJsonDocument(json).toJson(), 0644, path);
}

EnsureOutcome ensurePlayer(const QString &gameDir, const QString &cacheDir, const EnsureOptions &options)
{
    auto game = fs::openDirectory(gameDir);
    if (!game)
        return failed(game.error());
    return ensurePlayerAt(game->get(), gameDir, cacheDir, options);
}

EnsureOutcome ensurePlayerAt(int gameFd, const QString &gameDir, const QString &cacheDir, const EnsureOptions &options)
{
    // What is read in the tree is read through the handle too.
    const QString root = fs::pinnedPath(gameFd, gameDir);
    const auto shown = [&](const Error &error) {
        Error copy = error;
        copy.message = fs::shownAs(copy.message, root, gameDir);
        return copy;
    };
    auto version = requiredUnityVersion(root);
    if (!version)
        return failed(shown(version.error()));
    say(options, QStringLiteral("the game needs Unity %1").arg(*version));

    EnsureReport report;
    report.version = *version;
    report.action = EnsureAction::Installed;
    if (auto installed = readPlayerMarker(root)) {
        report.previousVersion = installed->version;
        if (installed->version != *version) {
            say(options, QStringLiteral("the installed player is Unity %1, replacing it").arg(installed->version));
            report.action = EnsureAction::Replaced;
        } else if (const Status matches = checkInstalledPlayer(root, *installed); matches) {
            report.action = EnsureAction::AlreadyInstalled;
            report.revision = installed->revision;
            report.files = installed->files;
            say(options, QStringLiteral("the installed player matches Unity %1, nothing to do").arg(*version));
            // A call killed after its files were placed left the package.
            report.cleanupWarning = removePlayerCache(cacheDir);
            return EnsureOutcome{std::move(report), {}, net::NetError::None};
        } else {
            say(options, QStringLiteral("the installed player has changed: %1; reinstalling").arg(shown(matches.error()).message));
            report.action = EnsureAction::Repaired;
        }
    } else {
        say(options, QStringLiteral("no player installed by Tavern (%1)").arg(shown(installed.error()).message));
    }

    // 3. Which package.
    if (isCancelled(options.cancel))
        return failed(cancelledError(), net::NetError::Cancelled);
    net::Downloader api({options.apiBase}, options.network);
    const CancelSubscription stopApi(options.cancel, [&api] { api.cancelAll(); });
    net::Request query;
    query.path = releaseQueryPath(*version);
    query.maxBytes = options.maxApiBytes;
    const net::Outcome answer = net::fetch(api, query);
    if (!answer.ok())
        return failed(netError(answer, QStringLiteral("asking Unity's release API for %1").arg(*version)), answer.error);
    ReleaseParseOptions parse;
    parse.allowHttp = options.allowHttp;
    parse.maxPackageBytes = options.maxPackageBytes;
    auto package = parseReleaseResponse(answer.body, *version, parse);
    if (!package)
        return failed(package.error());
    report.revision = package->revision;
    report.packageUrl = package->url;
    report.packageSize = package->size;
    say(options, QStringLiteral("package %1 (%2 bytes, MD5 %3)").arg(package->url.toString()).arg(package->size).arg(md5Hex(package->md5)));

    // 4. The package, resumable.
    net::NetError network = net::NetError::None;
    const auto download = obtainPackage(*package, cacheDir, options, report, network);
    if (!download)
        return failed(download.error(), network);
    if (const Status stop = checkpointAt(options, u"player-downloaded"); !stop)
        return failed(stop.error());

    // 5. Extract into staging on the game's file system.
    if (isCancelled(options.cancel))
        return failed(cancelledError(), net::NetError::Cancelled);
    const StagingDirectory staging(gameFd, gameDir);
    if (!staging.valid())
        return failed(ioError(gameDir, QStringLiteral("cannot create a staging directory: ") + staging.error()));
    auto files = extractPlayerAt(download->fd.get(), download->path, staging.fd(), staging.path(), options.extract);
    if (!files)
        return failed(files.error().within(download->path));
    say(options, QStringLiteral("extracted and verified %1 player files").arg(files->size()));

    // 6. Into place, marker last.
    const Status installed = installFiles(gameFd, gameDir, staging.fd(), *package, *files);
    if (!installed)
        return failed(installed.error());
    report.files = std::move(*files);
    if (const Status stop = checkpointAt(options, u"player-placed"); !stop)
        return failed(stop.error());

    // 7. Nothing of the download is kept.
    report.cleanupWarning = removePlayerCache(cacheDir);
    say(options, QStringLiteral("Unity %1 player %2").arg(*version, nameOf(report.action)));
    return EnsureOutcome{std::move(report), {}, net::NetError::None};
}

} // namespace tavern::unity
