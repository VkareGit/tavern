// SPDX-License-Identifier: GPL-3.0-or-later
#include "gamelogs.h"

#include "gamehome.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <functional>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::game {

namespace {

QByteArray encoded(const QString &path)
{
    return QFile::encodeName(path);
}

Failure fileFailure(const QString &path, const char *what, int error)
{
    return makeFailure(GameError::FileError, path + QLatin1StringView(": ") + QLatin1StringView(what) + QLatin1StringView(": ") +
                                                 QString::fromLocal8Bit(std::strerror(error)));
}

bool writeAll(int fd, const char *data, qint64 size)
{
    qint64 done = 0;
    while (done < size) {
        const ssize_t wrote = ::write(fd, data + done, size_t(size - done));
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return false;
        done += wrote;
    }
    return true;
}

// A name for a temporary file of this process in a directory.
QByteArray temporaryName(const char *prefix)
{
    static std::atomic<unsigned> counter{0};
    return QByteArray(prefix) + QByteArray::number(qint64(::getpid())) + '-' + QByteArray::number(++counter) + ".tmp";
}

// What a log.config at `path` is, without following a link.
GameResult<NetLog> stateAt(const QString &path)
{
    struct stat status {};
    if (::lstat(encoded(path).constData(), &status) != 0) {
        if (errno == ENOENT || errno == ENOTDIR)
            return NetLog::Off;
        return fileFailure(path, "cannot look at it", errno);
    }
    if (!S_ISREG(status.st_mode) || status.st_size > maxLogConfigBytes)
        return NetLog::Foreign;
    const int fd = ::open(encoded(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT)
            return NetLog::Off;
        if (errno == ELOOP)
            return NetLog::Foreign;
        return fileFailure(path, "cannot read it", errno);
    }
    QByteArray bytes(maxLogConfigBytes + 1, Qt::Uninitialized);
    qint64 done = 0;
    while (done < bytes.size()) {
        const ssize_t got = ::read(fd, bytes.data() + done, size_t(bytes.size() - done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0) {
            const int error = errno;
            ::close(fd);
            return fileFailure(path, "cannot read it", error);
        }
        if (got == 0)
            break;
        done += got;
    }
    ::close(fd);
    bytes.truncate(qsizetype(done));
    return netLogOf(bytes);
}

} // namespace

QString nameOf(NetLog state)
{
    switch (state) {
    case NetLog::Off: return QStringLiteral("off");
    case NetLog::On: return QStringLiteral("on");
    case NetLog::Foreign: return QStringLiteral("foreign");
    }
    return QStringLiteral("off");
}

QString logConfigPath(const QString &homeRoot)
{
    // The folder of options.txt (gamehome.h optionsFilePath), where the
    // game looked for log.config in our trial.
    return gameDirectoriesUnder(homeRoot).home + QStringLiteral("/Library/Preferences/Blizzard/Hearthstone/log.config");
}

QByteArray netLogConfig()
{
    // The game's GameNetLogger at Debug (LogLevel=1) into its own file,
    // GameNetLogger.log, and nowhere else.
    return QByteArrayLiteral("[GameNetLogger]\n"
                             "LogLevel=1\n"
                             "FilePrinting=true\n"
                             "ConsolePrinting=false\n"
                             "ScreenPrinting=false\n");
}

bool onlyNetLogSections(QByteArrayView config)
{
    qsizetype from = 0;
    while (from <= config.size()) {
        qsizetype end = config.indexOf('\n', from);
        if (end < 0)
            end = config.size();
        const QByteArray line = config.sliced(from, end - from).toByteArray().trimmed();
        from = end + 1;
        if (!line.contains('[') && !line.contains(']'))
            continue;
        // A header is "[name]" and nothing else; a bracket anywhere else is
        // no line Tavern would write.
        if (!line.startsWith('[') || !line.endsWith(']') || line.count('[') != 1 || line.count(']') != 1)
            return false;
        const QByteArray name = line.mid(1, line.size() - 2).simplified().replace(' ', "").toLower();
        if (name != "gamenetlogger")
            return false;
    }
    return true;
}

NetLog netLogOf(const std::optional<QByteArray> &existing)
{
    if (!existing)
        return NetLog::Off;
    return *existing == netLogConfig() ? NetLog::On : NetLog::Foreign;
}

GameResult<NetLog> readNetLog(const QString &homeRoot)
{
    return stateAt(logConfigPath(homeRoot));
}

GameResult<NetLog> setNetLog(const QString &homeRoot, bool on)
{
    if (!QDir::isAbsolutePath(homeRoot))
        return makeFailure(GameError::Unsupported, QStringLiteral("game home: the root must be an absolute path"));
    const QString path = logConfigPath(homeRoot);
    const auto now = stateAt(path);
    if (!now || now.value() == NetLog::Foreign || now.value() == (on ? NetLog::On : NetLog::Off))
        return now;
    if (!on) {
        // Tavern's own file, read a moment ago: removed. A file changed in
        // between is no longer Tavern's and stays.
        if (::unlink(encoded(path).constData()) != 0 && errno != ENOENT)
            return fileFailure(path, "cannot remove it", errno);
        return NetLog::Off;
    }
    const QByteArray config = netLogConfig();
    // Never the login logger, whatever the constant above says one day.
    if (!onlyNetLogSections(config))
        return makeFailure(GameError::Unsupported, QStringLiteral("log.config: Tavern writes only the [GameNetLogger] section"));
    const QString folder = QFileInfo(path).absolutePath();
    if (auto made = makePrivateDirectories(folder); !made)
        return made.failure();
    const QString temporary = folder + QLatin1Char('/') + QString::fromLatin1(temporaryName(".log.config.tavern-"));
    const int fd = ::open(encoded(temporary).constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return fileFailure(temporary, "cannot create it", errno);
    ::fchmod(fd, 0644);
    const bool written = writeAll(fd, config.constData(), config.size()) && ::fsync(fd) == 0;
    const int writeError = errno;
    ::close(fd);
    if (!written) {
        ::unlink(encoded(temporary).constData());
        return fileFailure(temporary, "cannot write it", writeError);
    }
    // link(2) never replaces: a log.config that appeared meanwhile stays.
    const int linked = ::link(encoded(temporary).constData(), encoded(path).constData());
    const int linkError = errno;
    ::unlink(encoded(temporary).constData());
    if (linked != 0) {
        if (linkError == EEXIST)
            return stateAt(path);
        return fileFailure(path, "cannot create it", linkError);
    }
    return NetLog::On;
}

QString gameLogsFolder(const QString &homeRoot)
{
    return gameDirectoriesUnder(homeRoot).stateHome + QStringLiteral("/tavern");
}

bool isPlayerLogCopyName(QStringView name)
{
    static const QRegularExpression pattern(QStringLiteral("^player-\\d{8}-\\d{6}-\\d{3}\\.log$"));
    return pattern.matchView(name).hasMatch();
}

GameResult<KeptPlayerLog> keepPlayerLog(const QString &playerLog, const QString &folder, const QString &stamp, qint64 startedAtMs)
{
    KeptPlayerLog kept;
    const QString name = QStringLiteral("player-") + stamp + QStringLiteral(".log");
    if (!isPlayerLogCopyName(name))
        return makeFailure(GameError::Malformed, QStringLiteral("not a time stamp for a log copy: %1").arg(stamp));
    const int source = ::open(encoded(playerLog).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (source < 0) {
        // None (the game wrote no log), or a link: nothing to keep.
        if (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)
            return kept;
        return fileFailure(playerLog, "cannot read it", errno);
    }
    struct stat status {};
    if (::fstat(source, &status) != 0 || !S_ISREG(status.st_mode)
        || qint64(status.st_mtim.tv_sec) * 1000 + status.st_mtim.tv_nsec / 1000000 + 1000 < startedAtMs) {
        // Not a file, or an earlier run's log.
        ::close(source);
        return kept;
    }
    if (auto made = makePrivateDirectories(folder); !made) {
        ::close(source);
        return made.failure();
    }
    const int directory = ::open(encoded(folder).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) {
        const int error = errno;
        ::close(source);
        return fileFailure(folder, "cannot open the folder", error);
    }
    const qint64 size = status.st_size;
    const qint64 start = size > maxPlayerLogCopy ? size - maxPlayerLogCopy : 0;
    kept.shortened = start > 0;
    const QByteArray temporary = temporaryName(".player-");
    const int target = ::openat(directory, temporary.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (target < 0) {
        const int error = errno;
        ::close(source);
        ::close(directory);
        return fileFailure(folder + QLatin1Char('/') + QString::fromLatin1(temporary), "cannot create it", error);
    }
    ::fchmod(target, 0600);
    bool ok = true;
    if (kept.shortened) {
        const QByteArray note = QByteArray("[Tavern kept only the last ") + QByteArray::number(maxPlayerLogCopy / (1024 * 1024)) +
                                " MiB of this log; it had " + QByteArray::number(size) + " bytes]\n";
        ok = writeAll(target, note.constData(), note.size());
    }
    QByteArray buffer(1024 * 1024, Qt::Uninitialized);
    qint64 offset = start;
    while (ok && offset < size) {
        const ssize_t got = ::pread(source, buffer.data(), size_t(std::min<qint64>(buffer.size(), size - offset)), off_t(offset));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0) {
            ok = false;
            break;
        }
        if (got == 0)
            break; // the log was cut short meanwhile
        ok = writeAll(target, buffer.constData(), got);
        offset += got;
    }
    const int copyError = errno;
    ::close(source);
    ok = ok && ::fsync(target) == 0;
    ::close(target);
    if (!ok || ::renameat(directory, temporary.constData(), directory, encoded(name).constData()) != 0) {
        const int error = ok ? errno : copyError;
        ::unlinkat(directory, temporary.constData(), 0);
        ::close(directory);
        return fileFailure(folder + QLatin1Char('/') + name, "cannot write the copy", error);
    }
    ::fsync(directory);
    kept.copy = folder + QLatin1Char('/') + name;

    // The newest copies stay; the names sort by time.
    std::vector<QString> copies;
    if (DIR *listing = ::fdopendir(::dup(directory))) {
        while (const dirent *entry = ::readdir(listing)) {
            const QString entryName = QFile::decodeName(entry->d_name);
            struct stat entryStatus {};
            if (isPlayerLogCopyName(entryName) && ::fstatat(directory, entry->d_name, &entryStatus, AT_SYMLINK_NOFOLLOW) == 0
                && S_ISREG(entryStatus.st_mode))
                copies.push_back(entryName);
        }
        ::closedir(listing);
    }
    std::sort(copies.begin(), copies.end(), std::greater<>());
    for (std::size_t i = std::size_t(keptPlayerLogs); i < copies.size(); ++i)
        if (::unlinkat(directory, encoded(copies[i]).constData(), 0) == 0)
            kept.removed.append(copies[i]);
    ::close(directory);
    return kept;
}

} // namespace tavern::game
