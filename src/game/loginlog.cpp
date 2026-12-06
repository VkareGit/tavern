// SPDX-License-Identifier: GPL-3.0-or-later
#include "loginlog.h"

#include "atomicfile.h"
#include "tokenplace.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>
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

constexpr QByteArrayView loggedInLine = "We are now logged in, stopping processing challenges";
constexpr QByteArrayView repeatedAttemptsLine = "Multiple attempts likely failed with same auth token";
constexpr QByteArrayView repeatedTokenLine = "A repeated token was retrieved when disallowed";
constexpr QByteArrayView gaveUpLine = "Failed to get token to respond to login challenge";
constexpr QByteArrayView handedOverLine = "LoginService LoginService.UpdateStatus:Success";
constexpr QByteArrayView challengeLine = "Processing challenge, previous login challenge attempts";
constexpr QByteArrayView beginLine = "Beginning processing login challenges";

// Two seconds between Tavern's clock reading and the game's first write.
constexpr qint64 startSlackMs = 2000;
// More directories than any number of runs leaves.
constexpr int maxRunDirectories = 100000;

qint64 modifiedMs(const struct stat &status)
{
    return qint64(status.st_mtim.tv_sec) * 1000 + status.st_mtim.tv_nsec / 1000000;
}

QByteArray encoded(const QString &path)
{
    return QFile::encodeName(path);
}

// The last `limit` bytes of a regular file that is not a link, from its
// first whole line; nullopt when it cannot be read as one.
std::optional<QByteArray> readTail(const QString &path, qint64 limit)
{
    const int fd = ::open(encoded(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return std::nullopt;
    struct stat status {};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) {
        ::close(fd);
        return std::nullopt;
    }
    const qint64 size = status.st_size;
    const qint64 start = size > limit ? size - limit : 0;
    QByteArray bytes(qsizetype(size - start), Qt::Uninitialized);
    qint64 done = 0;
    while (done < bytes.size()) {
        const ssize_t got = ::pread(fd, bytes.data() + done, size_t(bytes.size() - done), off_t(start + done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        done += got;
    }
    ::close(fd);
    bytes.truncate(qsizetype(done));
    if (start > 0) {
        const qsizetype newline = bytes.indexOf('\n');
        bytes = newline < 0 ? QByteArray() : bytes.mid(newline + 1);
    }
    return bytes;
}

bool isRunDirectoryName(QByteArrayView name)
{
    // Hearthstone_YYYY_MM_DD_HH_MM_SS
    static const QRegularExpression pattern(QStringLiteral("^Hearthstone_\\d{4}(_\\d{2}){5}$"));
    return name.size() == 31 && pattern.match(QString::fromLatin1(name)).hasMatch();
}

} // namespace

QString nameOf(RunLogin verdict)
{
    switch (verdict) {
    case RunLogin::Unknown: return QStringLiteral("unknown");
    case RunLogin::LoggedIn: return QStringLiteral("logged-in");
    case RunLogin::Refused: return QStringLiteral("refused");
    case RunLogin::NoLogin: return QStringLiteral("no-login");
    case RunLogin::NoNetwork: return QStringLiteral("no-network");
    }
    return QStringLiteral("unknown");
}

std::optional<RunLogin> runLoginNamed(QStringView name)
{
    for (const RunLogin verdict : {RunLogin::Unknown, RunLogin::LoggedIn, RunLogin::Refused, RunLogin::NoLogin, RunLogin::NoNetwork})
        if (name == nameOf(verdict))
            return verdict;
    return std::nullopt;
}

RunLogin classifyLoginLog(QByteArrayView text)
{
    std::optional<RunLogin> decided;
    bool handedOver = false;
    bool asked = false;
    bool began = false;
    qsizetype from = 0;
    while (from < text.size()) {
        qsizetype end = text.indexOf('\n', from);
        if (end < 0)
            end = text.size();
        const QByteArrayView line = text.sliced(from, end - from);
        from = end + 1;
        if (line.size() > maxLoginLogLine)
            continue;
        if (line.contains(loggedInLine))
            decided = RunLogin::LoggedIn;
        else if (line.contains(repeatedAttemptsLine) || line.contains(repeatedTokenLine))
            decided = RunLogin::Refused;
        else if (line.contains(gaveUpLine))
            decided = handedOver ? RunLogin::Refused : RunLogin::NoLogin;
        else if (line.contains(handedOverLine))
            handedOver = true;
        else if (line.contains(challengeLine))
            asked = true;
        else if (line.contains(beginLine))
            began = true;
    }
    if (decided)
        return *decided;
    if (asked || handedOver)
        return RunLogin::Unknown;
    return began ? RunLogin::NoNetwork : RunLogin::Unknown;
}

RunLoginLog readRunLogin(const QString &gameDirectory, qint64 startedAtMs)
{
    RunLoginLog result;
    const QString logs = QDir::cleanPath(gameDirectory) + QStringLiteral("/Logs");
    struct stat logsStatus {};
    if (::lstat(encoded(logs).constData(), &logsStatus) != 0 || !S_ISDIR(logsStatus.st_mode))
        return result;
    DIR *directory = ::opendir(encoded(logs).constData());
    if (!directory)
        return result;
    std::vector<QByteArray> runs;
    while (const dirent *entry = ::readdir(directory)) {
        const QByteArrayView name(entry->d_name);
        if (isRunDirectoryName(name) && int(runs.size()) < maxRunDirectories)
            runs.emplace_back(name.toByteArray());
    }
    ::closedir(directory);
    // The names are the start times, so the newest comes first.
    std::sort(runs.begin(), runs.end(), std::greater<>());
    for (const QByteArray &run : runs) {
        const QString runPath = logs + QLatin1Char('/') + QString::fromLatin1(run);
        struct stat runStatus {};
        if (::lstat(encoded(runPath).constData(), &runStatus) != 0 || !S_ISDIR(runStatus.st_mode))
            continue;
        const QString log = runPath + QStringLiteral("/Login.log");
        struct stat logStatus {};
        if (::lstat(encoded(log).constData(), &logStatus) != 0 || !S_ISREG(logStatus.st_mode))
            continue;
        if (modifiedMs(logStatus) + startSlackMs < startedAtMs)
            // Older runs only from here on.
            break;
        const auto text = readTail(log, maxLoginLogBytes);
        if (!text)
            continue;
        result.verdict = classifyLoginLog(*text);
        result.run = QString::fromLatin1(run);
        return result;
    }
    return result;
}

std::optional<LoginStamp> savedLoginStamp(const QString &gameDirectory)
{
    // The token's own file; a token from before the token's own place, a
    // regular file in the game directory, counts as well.
    struct stat status {};
    const QString stored = tokenStorePath(gameDirectory);
    if (::lstat(encoded(stored).constData(), &status) != 0 || !S_ISREG(status.st_mode)) {
        const QString legacy = QDir::cleanPath(gameDirectory) + QStringLiteral("/token");
        if (::lstat(encoded(legacy).constData(), &status) != 0 || !S_ISREG(status.st_mode))
            return std::nullopt;
    }
    return LoginStamp{qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec, qint64(status.st_size)};
}

QString defaultLoginRecordPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + QStringLiteral("/tavern/game-login.json");
}

QByteArray loginRecordBytes(const LoginRecord &record)
{
    QJsonObject json{{QStringLiteral("format"), 1},
                     {QStringLiteral("lastGame"), nameOf(record.verdict)},
                     {QStringLiteral("at"), record.at.toUTC().toString(Qt::ISODate)}};
    // Nanoseconds do not fit a JSON number exactly, so both are text.
    if (record.login)
        json.insert(QStringLiteral("login"), QJsonObject{{QStringLiteral("modifiedNs"), QString::number(record.login->modifiedNs)},
                                                         {QStringLiteral("size"), QString::number(record.login->size)}});
    return QJsonDocument(json).toJson(QJsonDocument::Indented);
}

std::optional<LoginRecord> parseLoginRecord(QByteArrayView bytes)
{
    if (bytes.size() > maxLoginRecordBytes)
        return std::nullopt;
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes.toByteArray(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    const QJsonObject json = document.object();
    if (json.value(QStringLiteral("format")).toInt() != 1)
        return std::nullopt;
    const auto verdict = runLoginNamed(json.value(QStringLiteral("lastGame")).toString());
    if (!verdict)
        return std::nullopt;
    LoginRecord record;
    record.verdict = *verdict;
    record.at = QDateTime::fromString(json.value(QStringLiteral("at")).toString(), Qt::ISODate);
    if (json.contains(QStringLiteral("login"))) {
        const QJsonObject login = json.value(QStringLiteral("login")).toObject();
        bool timeOk = false, sizeOk = false;
        const qint64 modified = login.value(QStringLiteral("modifiedNs")).toString().toLongLong(&timeOk);
        const qint64 size = login.value(QStringLiteral("size")).toString().toLongLong(&sizeOk);
        if (!timeOk || !sizeOk || size < 0)
            return std::nullopt;
        record.login = LoginStamp{modified, size};
    }
    return record;
}

std::optional<LoginRecord> readLoginRecord(const QString &path)
{
    if (path.isEmpty())
        return std::nullopt;
    const auto bytes = readSmallFile(path, maxLoginRecordBytes);
    if (!bytes)
        return std::nullopt;
    return parseLoginRecord(bytes.value());
}

GameResult<bool> recordRunLogin(const QString &recordPath, const QString &gameDirectory, RunLogin verdict, const QDateTime &at)
{
    if (recordPath.isEmpty() || (verdict != RunLogin::LoggedIn && verdict != RunLogin::Refused))
        return false;
    const QString folder = QFileInfo(recordPath).absolutePath();
    if (!QDir().mkpath(folder))
        return makeFailure(GameError::FileError, QStringLiteral("cannot create %1").arg(folder));
    QFile::setPermissions(folder, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    const QByteArray bytes = loginRecordBytes(LoginRecord{verdict, at, savedLoginStamp(gameDirectory)});
    const auto written = writeFileAtomically(recordPath, std::span(reinterpret_cast<const unsigned char *>(bytes.constData()), size_t(bytes.size())), 0600);
    if (!written)
        return written.failure();
    return true;
}

bool savedLoginRefused(const QString &recordPath, const QString &gameDirectory)
{
    const auto record = readLoginRecord(recordPath);
    if (!record || record->verdict != RunLogin::Refused || !record->login)
        return false;
    const auto now = savedLoginStamp(gameDirectory);
    return now && *now == *record->login;
}

} // namespace tavern::game
