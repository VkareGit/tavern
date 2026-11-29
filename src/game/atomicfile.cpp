// SPDX-License-Identifier: GPL-3.0-or-later
// Written for tasks 34 and 31 from card doc-7 fact 3 and card doc-8 F5/F7;
// see atomicfile.h for the steps and why.

#include "atomicfile.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QLatin1StringView>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::game {

namespace {

Failure fileFailure(const QString &path, const char *what, int error)
{
    return makeFailure(GameError::FileError, path + QLatin1StringView(": ") + QLatin1StringView(what) +
                                                 QLatin1StringView(": ") + QString::fromLocal8Bit(std::strerror(error)));
}

// Closes a descriptor on every exit path; close() errors after a successful
// fsync are reported by the caller, which closes explicitly.
class Descriptor {
public:
    explicit Descriptor(int fd) : m_fd(fd) {}
    ~Descriptor()
    {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
    int get() const noexcept { return m_fd; }
    int release() noexcept
    {
        const int fd = m_fd;
        m_fd = -1;
        return fd;
    }

private:
    int m_fd;
};

bool writeAll(int fd, std::span<const unsigned char> bytes)
{
    std::size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

} // namespace

GameStatus writeFileAtomically(const QString &path, std::span<const unsigned char> bytes, mode_t mode)
{
    const QFileInfo target(path);
    const QString directory = target.absolutePath();
    const QByteArray encodedDirectory = QFile::encodeName(directory);
    struct stat directoryStat {};
    if (::stat(encodedDirectory.constData(), &directoryStat) != 0 || !S_ISDIR(directoryStat.st_mode))
        return makeFailure(GameError::NotFound, directory + QLatin1StringView(": the directory does not exist"));

    // A leading dot keeps the temporary file out of a casual listing; the
    // random suffix keeps two writers apart.
    QByteArray temporary = QFile::encodeName(directory + QLatin1StringView("/.") + target.fileName() +
                                             QLatin1StringView(".tmp-XXXXXX"));
    Descriptor fd(::mkostemp(temporary.data(), O_CLOEXEC));
    if (fd.get() < 0)
        return fileFailure(path, "cannot create a temporary file", errno);
    const QString temporaryName = QFile::decodeName(temporary);
    auto fail = [&](const char *what) {
        const int error = errno;
        ::unlink(temporary.constData());
        return fileFailure(temporaryName, what, error);
    };

    if (::fchmod(fd.get(), mode) != 0)
        return fail("cannot set the mode");
    if (!writeAll(fd.get(), bytes))
        return fail("cannot write");
    if (::fsync(fd.get()) != 0)
        return fail("cannot fsync");
    if (::close(fd.release()) != 0)
        return fail("cannot close");
    if (::rename(temporary.constData(), QFile::encodeName(path).constData()) != 0) {
        const int error = errno;
        ::unlink(temporary.constData());
        return fileFailure(path, "cannot replace", error);
    }

    // The rename is in the directory's own data; without this a crash can
    // bring back the old file (or no file) after the call said it was done.
    Descriptor directoryFd(::open(encodedDirectory.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (directoryFd.get() < 0 || ::fsync(directoryFd.get()) != 0)
        return fileFailure(directory, "cannot fsync the directory", errno);
    return {};
}

GameResult<QByteArray> readSmallFile(const QString &path, qint64 limit)
{
    QFile file(path);
    if (!file.exists())
        return makeFailure(GameError::NotFound, path + QLatin1StringView(": does not exist"));
    if (!file.open(QIODevice::ReadOnly))
        return makeFailure(GameError::FileError, path + QLatin1StringView(": cannot open: ") + file.errorString());
    if (file.size() > limit)
        return makeFailure(GameError::TooLarge, path + QLatin1StringView(": larger than ") + QString::number(limit) +
                                                    QLatin1StringView(" bytes"));
    // One byte past the limit, so a file that grew after size() is noticed.
    QByteArray data = file.read(limit + 1);
    if (file.error() != QFileDevice::NoError)
        return makeFailure(GameError::FileError, path + QLatin1StringView(": cannot read: ") + file.errorString());
    if (data.size() > limit)
        return makeFailure(GameError::TooLarge, path + QLatin1StringView(": larger than ") + QString::number(limit) +
                                                    QLatin1StringView(" bytes"));
    return data;
}

} // namespace tavern::game
