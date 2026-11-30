// SPDX-License-Identifier: GPL-3.0-or-later
#include "playerextract.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <array>
#include <optional>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dirhandle.h"
#include "playerfiles.h"

namespace tavern::unity {

namespace {

constexpr qint64 readPiece = qint64(1) << 20;

Error malformed(const QString &message) { return makeError(ErrorKind::Malformed, message); }

Error fileError(const QString &path, const QString &what)
{
    return makeError(ErrorKind::Io, QStringLiteral("%1: %2").arg(path, what));
}

Md5 toMd5(const QByteArray &digest)
{
    Md5 md5{};
    for (std::size_t i = 0; i < md5.size() && qsizetype(i) < digest.size(); ++i)
        md5[i] = static_cast<quint8>(digest.at(qsizetype(i)));
    return md5;
}

// Reads exactly `length` bytes at `offset`.
Result<QByteArray> readExactly(QFile &file, qint64 offset, qint64 length)
{
    if (!file.seek(offset))
        return fileError(file.fileName(), QStringLiteral("cannot seek to %1").arg(offset));
    QByteArray bytes = file.read(length);
    if (bytes.size() != length)
        return malformed(QStringLiteral("xar: the file ends at %1, %2 bytes were expected there").arg(offset + bytes.size()).arg(length));
    return bytes;
}

// Writes the six wanted entries into the staging directory as the cpio
// reader hands them over.
class StagingSink : public CpioSink {
public:
    StagingSink(int stagingFd, QString stagingDir, const ExtractLimits &limits) : m_fd(stagingFd), m_dir(std::move(stagingDir)), m_limits(limits)
    {
    }

    Result<bool> begin(const CpioEntry &entry) override
    {
        const int index = playerFileIndex(entry.name);
        if (index < 0)
            return false;
        const PlayerFile &wanted = playerFiles[std::size_t(index)];
        if (m_files[std::size_t(index)])
            return makeError(ErrorKind::Ambiguous, QStringLiteral("cpio: %1 is in the payload twice").arg(entry.name));
        // A symlink, directory or device under a wanted name is not the
        // player file; it is refused, never created.
        if (!entry.isRegular())
            return makeError(ErrorKind::Unsupported, QStringLiteral("cpio: %1 is not a regular file (mode %2)")
                                                         .arg(entry.name)
                                                         .arg(entry.mode, 6, 8, QLatin1Char('0')));
        if (entry.nlink != 1)
            return makeError(ErrorKind::Unsupported,
                             QStringLiteral("cpio: %1 is a hard link (%2 links)").arg(entry.name).arg(entry.nlink));
        if (entry.size > m_limits.maxFileBytes)
            return makeError(ErrorKind::TooLarge, QStringLiteral("cpio: %1 has %2 bytes, the limit is %3")
                                                      .arg(entry.name)
                                                      .arg(entry.size)
                                                      .arg(m_limits.maxFileBytes));
        const QString path = m_dir + QLatin1Char('/') + QLatin1String(wanted.target);
        // Beneath the staging directory's handle: its directories are made
        // there, never through a link.
        const auto [parent, name] = fs::splitLast(QLatin1String(wanted.target));
        auto directory = fs::makeDirectoriesBeneath(m_fd, parent, m_dir + QLatin1Char('/') + parent);
        if (!directory)
            return fileError(path, QStringLiteral("cannot create its directory: ") + directory.error().message);
        // O_EXCL: the staging directory is fresh, so an existing file (or a
        // symlink planted there) is an error, not something to write through.
        m_out = fs::Fd(::openat(directory->get(), name.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (!m_out.valid())
            return fileError(path, fs::errnoText(errno));
        m_path = path;
        m_hash.reset();
        m_current = index;
        m_written = 0;
        m_expected = entry.size;
        m_mode = entry.mode & playerModeMask;
        return true;
    }

    Status data(QByteArrayView piece) override
    {
        m_hash.addData(piece);
        for (qsizetype done = 0; done < piece.size();) {
            const ssize_t wrote = ::write(m_out.get(), piece.data() + done, std::size_t(piece.size() - done));
            if (wrote < 0 && errno == EINTR)
                continue;
            if (wrote < 0)
                return fileError(m_path, fs::errnoText(errno));
            done += wrote;
        }
        m_written += quint64(piece.size());
        return {};
    }

    Status end() override
    {
        const QString path = m_path;
        if (m_written != m_expected)
            return malformed(QStringLiteral("cpio: %1 got %2 of %3 bytes").arg(path).arg(m_written).arg(m_expected));
        // fchmod on the open descriptor, so the mode lands on the file that
        // was written even if the name were swapped meanwhile; fsync so the
        // later rename never publishes a file whose data is not on disk.
        if (::fchmod(m_out.get(), mode_t(m_mode)) != 0 || ::fsync(m_out.get()) != 0)
            return fileError(path, QStringLiteral("cannot set the mode or sync"));
        const PlayerFile &wanted = playerFiles[std::size_t(m_current)];
        m_files[std::size_t(m_current)] = ExtractedFile{QLatin1String(wanted.target), qint64(m_written), toMd5(m_hash.result()), m_mode};
        m_out.reset();
        m_path.clear();
        return {};
    }

    // The files in playerFiles order, or which ones are missing.
    Result<std::vector<ExtractedFile>> files() const
    {
        std::vector<ExtractedFile> files;
        QStringList missing;
        for (std::size_t i = 0; i < playerFiles.size(); ++i) {
            if (m_files[i])
                files.push_back(*m_files[i]);
            else
                missing << QLatin1String(playerFiles[i].source);
        }
        if (!missing.isEmpty())
            return makeError(ErrorKind::NotFound, QStringLiteral("cpio: the payload lacks %1").arg(missing.join(u", ")));
        return files;
    }

private:
    int m_fd = -1;
    QString m_dir;
    const ExtractLimits &m_limits;
    std::array<std::optional<ExtractedFile>, playerFiles.size()> m_files{};
    fs::Fd m_out;
    QString m_path;
    QCryptographicHash m_hash{QCryptographicHash::Md5};
    int m_current = -1;
    quint64 m_written = 0;
    quint64 m_expected = 0;
    quint32 m_mode = 0;
};

// The Payload entry checked for what the extraction relies on.
Status checkPayloadData(const XarFile &payload, quint64 heapBytes)
{
    const XarData &data = *payload.data;
    if (data.encoding != u"application/octet-stream")
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("xar: %1 is stored with encoding '%2', only application/octet-stream is implemented")
                             .arg(payload.path, data.encoding));
    if (data.length != data.size)
        return malformed(QStringLiteral("xar: %1 is stored as is but its length %2 differs from its size %3")
                             .arg(payload.path)
                             .arg(data.length)
                             .arg(data.size));
    if (!data.extracted || data.extracted->style != u"sha1")
        return makeError(ErrorKind::Unsupported, QStringLiteral("xar: %1 has no SHA-1 extracted-checksum").arg(payload.path));
    if (data.archived && data.archived->digest != data.extracted->digest)
        return malformed(QStringLiteral("xar: %1 is stored as is but its two checksums differ").arg(payload.path));
    if (data.offset > heapBytes || data.length > heapBytes - data.offset)
        return malformed(QStringLiteral("xar: %1 (offset %2, %3 bytes) lies outside the heap of %4 bytes")
                             .arg(payload.path)
                             .arg(data.offset)
                             .arg(data.length)
                             .arg(heapBytes));
    if (data.length == 0)
        return malformed(QStringLiteral("xar: %1 is empty").arg(payload.path));
    return {};
}

} // namespace

Result<Md5> md5OfFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fileError(path, file.errorString());
    QCryptographicHash hash(QCryptographicHash::Md5);
    if (!hash.addData(&file))
        return fileError(path, QStringLiteral("cannot be read"));
    return toMd5(hash.result());
}

Result<std::vector<ExtractedFile>> extractPlayer(const QString &packagePath, const QString &stagingDir, const ExtractLimits &limits)
{
    QFile package(packagePath);
    if (!package.open(QIODevice::ReadOnly))
        return fileError(packagePath, package.errorString());
    return extractPlayer(package.handle(), packagePath, stagingDir, limits);
}

Result<std::vector<ExtractedFile>> extractPlayer(int packageFd, const QString &packagePath, const QString &stagingDir,
                                                 const ExtractLimits &limits)
{
    if (!QDir().mkpath(stagingDir))
        return fileError(stagingDir, QStringLiteral("cannot create the directory"));
    auto staging = fs::openDirectory(stagingDir);
    if (!staging)
        return staging.error();
    return extractPlayerAt(packageFd, packagePath, staging->get(), stagingDir, limits);
}

Result<std::vector<ExtractedFile>> extractPlayerAt(int packageFd, const QString &packagePath, int stagingFd, const QString &stagingDir,
                                                   const ExtractLimits &limits)
{
    QFile package;
    if (!package.open(packageFd, QIODevice::ReadOnly, QFileDevice::DontCloseHandle))
        return fileError(packagePath, package.errorString());
    const qint64 fileSize = package.size();

    auto head = readExactly(package, 0, xarMinHeaderSize);
    if (!head)
        return head.error();
    auto header = parseXarHeader(*head, limits.xar);
    if (!header)
        return header.error();
    // The TOC is capped at 1 MiB by the limits, so it is read whole.
    auto compressed = readExactly(package, header->headerSize, qint64(header->tocCompressed));
    if (!compressed)
        return compressed.error();
    auto xml = inflateXarToc(*compressed, *header, limits.xar);
    if (!xml)
        return xml.error();
    auto toc = parseXarToc(*xml, limits.xar);
    if (!toc)
        return toc.error();

    const qint64 heap = qint64(header->headerSize) + qint64(header->tocCompressed);
    if (heap > fileSize)
        return malformed(QStringLiteral("xar: the file ends inside the TOC"));
    const quint64 heapBytes = quint64(fileSize - heap);
    if (toc->checksumOffset > heapBytes || toc->checksumSize > heapBytes - toc->checksumOffset)
        return malformed(QStringLiteral("xar: the TOC checksum lies outside the file"));
    auto digest = readExactly(package, heap + qint64(toc->checksumOffset), qint64(std::min<quint64>(toc->checksumSize, 64)));
    if (!digest)
        return digest.error();
    const Status tocChecked = checkXarTocChecksum(*toc, *compressed, *digest);
    if (!tocChecked)
        return tocChecked.error();

    auto payload = findComponentPayload(*toc);
    if (!payload)
        return payload.error();
    const Status payloadChecked = checkPayloadData(*payload, heapBytes);
    if (!payloadChecked)
        return payloadChecked.error();

    if (!package.seek(heap + qint64(payload->data->offset)))
        return fileError(packagePath, QStringLiteral("cannot seek to the Payload"));
    QCryptographicHash sha1(QCryptographicHash::Sha1);
    GzipDecoder gzip(limits.gzip);
    CpioReader cpio(limits.cpio);
    StagingSink sink(stagingFd, stagingDir, limits);
    const ByteSink toCpio = [&cpio, &sink](QByteArrayView inflated) { return cpio.feed(inflated, sink); };
    QByteArray piece;
    for (qint64 left = qint64(payload->data->length); left > 0;) {
        piece = package.read(std::min(left, readPiece));
        if (piece.isEmpty())
            return malformed(QStringLiteral("xar: the file ends inside %1 (%2 bytes short)").arg(payload->path).arg(left));
        left -= piece.size();
        sha1.addData(piece);
        const Status fed = gzip.feed(piece, toCpio);
        if (!fed)
            return fed.error().within(payload->path);
    }
    const Status gzipDone = gzip.finish();
    if (!gzipDone)
        return gzipDone.error().within(payload->path);
    const Status cpioDone = cpio.finish();
    if (!cpioDone)
        return cpioDone.error().within(payload->path);
    const QByteArray actual = sha1.result();
    if (actual != payload->data->extracted->digest)
        return makeError(ErrorKind::Mismatch, QStringLiteral("xar: SHA-1 of %1 is %2, the TOC says %3")
                                                  .arg(payload->path, QString::fromLatin1(actual.toHex()),
                                                       QString::fromLatin1(payload->data->extracted->digest.toHex())));
    auto files = sink.files();
    if (!files)
        return files.error();

    // Read back what was written: the size, the MD5 and the mode on disk
    // must be what was streamed.
    for (const ExtractedFile &file : *files) {
        const QString path = stagingDir + QLatin1Char('/') + file.target;
        const fs::Fd written(fs::openBeneath(stagingFd, QFile::encodeName(file.target), O_RDONLY));
        struct stat status{};
        if (!written.valid() || ::fstat(written.get(), &status) != 0 || !S_ISREG(status.st_mode))
            return fileError(path, QStringLiteral("is gone from the staging directory"));
        if (status.st_size != file.size || (quint32(status.st_mode) & 07777) != file.mode)
            return makeError(ErrorKind::Mismatch, QStringLiteral("%1: %2 bytes mode %3 on disk, %4 bytes mode %5 written")
                                                      .arg(path)
                                                      .arg(status.st_size)
                                                      .arg(quint32(status.st_mode) & 07777, 4, 8, QLatin1Char('0'))
                                                      .arg(file.size)
                                                      .arg(file.mode, 4, 8, QLatin1Char('0')));
        QFile readBack;
        QCryptographicHash hash(QCryptographicHash::Md5);
        if (!readBack.open(written.get(), QIODevice::ReadOnly, QFileDevice::DontCloseHandle) || !hash.addData(&readBack))
            return fileError(path, QStringLiteral("cannot be read back"));
        if (toMd5(hash.result()) != file.md5)
            return makeError(ErrorKind::Mismatch, QStringLiteral("%1: MD5 on disk differs from the bytes written").arg(path));
    }
    return files;
}

} // namespace tavern::unity
