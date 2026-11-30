// SPDX-License-Identifier: GPL-3.0-or-later
#include "savedlocations.h"

#include "atomicfile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>

#include <cerrno>
#include <cstring>
#include <span>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::locations {

namespace {

constexpr qint64 maxSettingsBytes = 1024 * 1024;

const QStringList &locationKeys()
{
    static const QStringList keys{QStringLiteral("tavernFolder"), QStringLiteral("tavernFolderId"), QStringLiteral("locations"),
                                  QStringLiteral("folderMove"), QStringLiteral("storeFrom"), QStringLiteral("storeMove")};
    return keys;
}

// A path from "/", without NUL (as settingsfile.cpp checks "locations").
bool usablePath(const QJsonValue &value)
{
    return value.isString() && value.toString().startsWith(QLatin1Char('/')) && !value.toString().contains(QChar(0));
}

struct Read {
    bool exists = false;
    QString unreadable;
    QJsonObject object;
};

Read readObject(const QString &path)
{
    Read read;
    auto bytes = game::readSmallFile(path, maxSettingsBytes);
    if (!bytes) {
        if (bytes.failure().kind != game::GameError::NotFound) {
            read.exists = true;
            read.unreadable = bytes.failure().message;
        }
        return read;
    }
    read.exists = true;
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes.value(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject() || bytes.value().contains('\0')) {
        read.unreadable = QStringLiteral("%1 is not a JSON object").arg(path);
        return read;
    }
    read.object = document.object();
    return read;
}

} // namespace

// A name of one component, as the staging directory's is.
bool usableName(const QString &name)
{
    return !name.isEmpty() && !name.contains(QLatin1Char('/')) && name != QLatin1String(".") && name != QLatin1String("..")
        && !name.contains(QChar(0));
}

QJsonObject MoveRecord::toJson() const
{
    QJsonObject object{{QStringLiteral("id"), id},
                       {QStringLiteral("from"), from},
                       {QStringLiteral("to"), to},
                       {QStringLiteral("method"), method == Method::Rename ? QStringLiteral("rename")
                                                  : method == Method::Copy ? QStringLiteral("copy")
                                                                           : QStringLiteral("entries")},
                       {QStringLiteral("createdTarget"), createdTarget},
                       {QStringLiteral("fromDevice"), QString::number(fromDevice)},
                       {QStringLiteral("fromInode"), QString::number(fromInode)}};
    if (!staging.isEmpty())
        object.insert(QStringLiteral("staging"), staging);
    if (stagingDevice != 0 || stagingInode != 0) {
        object.insert(QStringLiteral("stagingDevice"), QString::number(stagingDevice));
        object.insert(QStringLiteral("stagingInode"), QString::number(stagingInode));
    }
    if (!manifest.isEmpty())
        object.insert(QStringLiteral("manifest"), manifest);
    const auto identity = [&object](const char *device, const char *inode, quint64 d, quint64 i) {
        if (d != 0 || i != 0) {
            object.insert(QLatin1String(device), QString::number(d));
            object.insert(QLatin1String(inode), QString::number(i));
        }
    };
    identity("fromParentDevice", "fromParentInode", fromParentDevice, fromParentInode);
    identity("toParentDevice", "toParentInode", toParentDevice, toParentInode);
    identity("targetDevice", "targetInode", targetDevice, targetInode);
    if (!entries.isEmpty())
        object.insert(QStringLiteral("entries"), QJsonArray::fromStringList(entries));
    if (!kept.isEmpty())
        object.insert(QStringLiteral("kept"), QJsonArray::fromStringList(kept));
    return object;
}

QJsonObject StoreRecord::toJson() const
{
    QJsonObject object{{QStringLiteral("id"), id}, {QStringLiteral("staging"), staging}};
    if (stagingDevice != 0 || stagingInode != 0) {
        object.insert(QStringLiteral("stagingDevice"), QString::number(stagingDevice));
        object.insert(QStringLiteral("stagingInode"), QString::number(stagingInode));
    }
    if (!manifest.isEmpty())
        object.insert(QStringLiteral("manifest"), manifest);
    return object;
}

std::optional<StoreRecord> StoreRecord::fromJson(const QJsonObject &object)
{
    StoreRecord record;
    record.id = object.value(QStringLiteral("id")).toString();
    record.staging = object.value(QStringLiteral("staging")).toString();
    if (record.id.isEmpty() || !usableName(record.staging))
        return std::nullopt;
    bool deviceOk = true, inodeOk = true;
    if (object.contains(QStringLiteral("stagingDevice"))) {
        record.stagingDevice = object.value(QStringLiteral("stagingDevice")).toString().toULongLong(&deviceOk);
        record.stagingInode = object.value(QStringLiteral("stagingInode")).toString().toULongLong(&inodeOk);
    }
    record.manifest = object.value(QStringLiteral("manifest")).toString();
    if (!deviceOk || !inodeOk)
        return std::nullopt;
    return record;
}

std::optional<MoveRecord> MoveRecord::fromJson(const QJsonObject &object)
{
    MoveRecord record;
    const QString method = object.value(QStringLiteral("method")).toString();
    if (!usablePath(object.value(QStringLiteral("from"))) || !usablePath(object.value(QStringLiteral("to")))
        || (method != QLatin1String("rename") && method != QLatin1String("copy") && method != QLatin1String("entries"))
        || !object.value(QStringLiteral("id")).isString())
        return std::nullopt;
    bool deviceOk = false, inodeOk = false;
    record.fromDevice = object.value(QStringLiteral("fromDevice")).toString().toULongLong(&deviceOk);
    record.fromInode = object.value(QStringLiteral("fromInode")).toString().toULongLong(&inodeOk);
    if (!deviceOk || !inodeOk)
        return std::nullopt;
    record.id = object.value(QStringLiteral("id")).toString();
    record.from = QDir::cleanPath(object.value(QStringLiteral("from")).toString());
    record.to = QDir::cleanPath(object.value(QStringLiteral("to")).toString());
    record.method = method == QLatin1String("rename") ? Method::Rename : method == QLatin1String("copy") ? Method::Copy : Method::Entries;
    record.createdTarget = object.value(QStringLiteral("createdTarget")).toBool();
    record.staging = object.value(QStringLiteral("staging")).toString();
    if (!record.staging.isEmpty() && !usableName(record.staging))
        return std::nullopt;
    if (object.contains(QStringLiteral("stagingDevice"))) {
        bool stagingDeviceOk = false, stagingInodeOk = false;
        record.stagingDevice = object.value(QStringLiteral("stagingDevice")).toString().toULongLong(&stagingDeviceOk);
        record.stagingInode = object.value(QStringLiteral("stagingInode")).toString().toULongLong(&stagingInodeOk);
        if (!stagingDeviceOk || !stagingInodeOk)
            return std::nullopt;
    }
    record.manifest = object.value(QStringLiteral("manifest")).toString();
    const auto identity = [&object](const char *device, const char *inode, quint64 &d, quint64 &i) {
        if (!object.contains(QLatin1String(device)))
            return true;
        bool deviceOk = false, inodeOk = false;
        d = object.value(QLatin1String(device)).toString().toULongLong(&deviceOk);
        i = object.value(QLatin1String(inode)).toString().toULongLong(&inodeOk);
        return deviceOk && inodeOk;
    };
    if (!identity("fromParentDevice", "fromParentInode", record.fromParentDevice, record.fromParentInode)
        || !identity("toParentDevice", "toParentInode", record.toParentDevice, record.toParentInode)
        || !identity("targetDevice", "targetInode", record.targetDevice, record.targetInode))
        return std::nullopt;
    // Names of one component each, as the folder held them.
    const auto names = [&object](const char *key, QStringList &into) {
        for (const QJsonValue &value : object.value(QLatin1String(key)).toArray()) {
            if (!value.isString() || !usableName(value.toString()))
                return false;
            into.append(value.toString());
        }
        return true;
    };
    if (!names("entries", record.entries) || !names("kept", record.kept))
        return std::nullopt;
    // An Entries move names its staging directory from the start.
    if (record.method == Method::Entries && record.staging.isEmpty())
        return std::nullopt;
    return record;
}

Saved readSaved(const QString &settingsPath)
{
    Saved saved;
    const Read read = readObject(settingsPath);
    saved.exists = read.exists;
    saved.unreadable = read.unreadable;
    if (!read.unreadable.isEmpty())
        return saved;
    const QJsonObject &object = read.object;
    const auto refuse = [&saved, &settingsPath](const QString &key) {
        saved.unreadable = QStringLiteral("%1: \"%2\" is not an absolute path").arg(settingsPath, key);
    };
    if (object.contains(QStringLiteral("tavernFolder"))) {
        if (!usablePath(object.value(QStringLiteral("tavernFolder")))) {
            refuse(QStringLiteral("tavernFolder"));
            return saved;
        }
        saved.folder = QDir::cleanPath(object.value(QStringLiteral("tavernFolder")).toString());
    }
    if (object.contains(QStringLiteral("storeFrom"))) {
        if (!usablePath(object.value(QStringLiteral("storeFrom")))) {
            refuse(QStringLiteral("storeFrom"));
            return saved;
        }
        saved.storeFrom = QDir::cleanPath(object.value(QStringLiteral("storeFrom")).toString());
    }
    saved.folderId = object.value(QStringLiteral("tavernFolderId")).toString();
    if (object.contains(QStringLiteral("storeMove"))) {
        saved.storeMove = StoreRecord::fromJson(object.value(QStringLiteral("storeMove")).toObject());
        if (!saved.storeMove) {
            saved.unreadable = QStringLiteral("%1: \"storeMove\" cannot be read").arg(settingsPath);
            return saved;
        }
    }
    const QJsonObject paths = object.value(QStringLiteral("locations")).toObject();
    const auto take = [&](const char *key, QString &into) {
        if (!paths.contains(QLatin1String(key)))
            return true;
        if (!usablePath(paths.value(QLatin1String(key)))) {
            refuse(QStringLiteral("locations: %1").arg(QLatin1String(key)));
            return false;
        }
        into = QDir::cleanPath(paths.value(QLatin1String(key)).toString());
        return true;
    };
    if (!take("gameDirectory", saved.custom.gameDirectory) || !take("gameHome", saved.custom.gameHome) || !take("store", saved.custom.store)
        || !take("standIns", saved.standIns))
        return saved;
    if (object.contains(QStringLiteral("folderMove"))) {
        saved.move = MoveRecord::fromJson(object.value(QStringLiteral("folderMove")).toObject());
        if (!saved.move)
            saved.unreadable = QStringLiteral("%1: \"folderMove\" cannot be read").arg(settingsPath);
    }
    return saved;
}

std::optional<SettingsLock> SettingsLock::take(const QString &settingsPath, QString *error)
{
    const QString directory = QFileInfo(settingsPath).absolutePath();
    if (!QFileInfo(directory).isDir()) {
        // Only the settings directory itself; its parent (the configuration
        // home) is expected to be there.
        if (::mkdir(QFile::encodeName(directory).constData(), 0700) != 0 && errno != EEXIST && !QDir().mkpath(directory)) {
            *error = QStringLiteral("cannot create %1").arg(directory);
            return std::nullopt;
        }
    }
    const int fd = ::open(QFile::encodeName(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        *error = QStringLiteral("cannot open %1: %2").arg(directory, QString::fromLocal8Bit(std::strerror(errno)));
        return std::nullopt;
    }
    while (::flock(fd, LOCK_EX) != 0) {
        if (errno == EINTR)
            continue;
        *error = QStringLiteral("cannot lock %1: %2").arg(directory, QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return std::nullopt;
    }
    SettingsLock lock;
    lock.m_fd = fd;
    return lock;
}

SettingsLock::SettingsLock(SettingsLock &&other) noexcept : m_fd(other.m_fd)
{
    other.m_fd = -1;
}

SettingsLock::~SettingsLock()
{
    if (m_fd >= 0)
        ::close(m_fd);
}

namespace {

QString systemText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

// fsync(2) of an open directory, failing on purpose for the tests.
int syncDirectoryFd(int fd)
{
    if (testing::failDirectorySyncs > 0) {
        --testing::failDirectorySyncs;
        errno = EIO;
        return -1;
    }
    return ::fsync(fd);
}

} // namespace

SettingsWrite writeFileChecked(const QString &path, const QByteArray &bytes, mode_t mode)
{
    SettingsWrite result;
    result.state = SettingsWrite::State::Failed;
    const QFileInfo info(path);
    const QByteArray directory = QFile::encodeName(info.absolutePath());
    const int dir = ::open(directory.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) {
        result.error = QStringLiteral("cannot open %1: %2").arg(info.absolutePath(), systemText(errno));
        return result;
    }
    const QByteArray name = QFile::encodeName(info.fileName());
    const QByteArray part = name + "." + QByteArray::number(::getpid()) + ".tavern-part";
    const auto fail = [&](const QString &what, int error) {
        ::unlinkat(dir, part.constData(), 0);
        ::close(dir);
        result.error = QStringLiteral("%1 %2: %3").arg(what, path, systemText(error));
        return result;
    };
    const int fd = ::openat(dir, part.constData(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0)
        return fail(QStringLiteral("cannot write"), errno);
    if (::fchmod(fd, mode) != 0) {
        const int error = errno;
        ::close(fd);
        return fail(QStringLiteral("cannot write"), error);
    }
    for (qsizetype done = 0; done < bytes.size();) {
        const ssize_t put = ::write(fd, bytes.constData() + done, std::size_t(bytes.size() - done));
        if (put < 0 && errno == EINTR)
            continue;
        if (put <= 0) {
            const int error = put < 0 ? errno : EIO;
            ::close(fd);
            return fail(QStringLiteral("cannot write"), error);
        }
        done += qsizetype(put);
    }
    if (::fsync(fd) != 0) {
        const int error = errno;
        ::close(fd);
        return fail(QStringLiteral("cannot flush"), error);
    }
    ::close(fd);
    if (::renameat(dir, part.constData(), dir, name.constData()) != 0)
        return fail(QStringLiteral("cannot replace"), errno);
    // In place from here on: only whether it is on the disk is open.
    if (syncDirectoryFd(dir) != 0) {
        result.state = SettingsWrite::State::Uncertain;
        result.error = QStringLiteral("%1 was written, but its directory could not be flushed to the disk: %2").arg(path, systemText(errno));
        ::close(dir);
        return result;
    }
    ::close(dir);
    result.state = SettingsWrite::State::Written;
    return result;
}

bool syncSettingsDirectory(const QString &settingsPath, QString *error)
{
    const QString directory = QFileInfo(settingsPath).absolutePath();
    const int dir = ::open(QFile::encodeName(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0 || syncDirectoryFd(dir) != 0) {
        *error = QStringLiteral("cannot flush %1: %2").arg(directory, systemText(errno));
        if (dir >= 0)
            ::close(dir);
        return false;
    }
    ::close(dir);
    return true;
}

bool syncDirectoryAt(int fd, const QString &shown, QString *error)
{
    if (syncDirectoryFd(fd) == 0)
        return true;
    if (error)
        *error = QStringLiteral("cannot flush %1 to its disk: %2").arg(shown, systemText(errno));
    return false;
}

SettingsWrite editSettingsChecked(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit)
{
    SettingsWrite result;
    result.state = SettingsWrite::State::Failed;
    Read read = readObject(settingsPath);
    if (!read.unreadable.isEmpty()) {
        result.error = QStringLiteral("%1; Tavern leaves it as it is").arg(read.unreadable);
        return result;
    }
    edit(read.object);
    const QString directory = QFileInfo(settingsPath).absolutePath();
    if (!QDir().mkpath(directory)) {
        result.error = QStringLiteral("cannot create %1").arg(directory);
        return result;
    }
    return writeFileChecked(settingsPath, QJsonDocument(read.object).toJson(QJsonDocument::Indented), 0600);
}

QString editSettingsFile(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit)
{
    const SettingsWrite written = editSettingsChecked(settingsPath, edit);
    return written.written() ? QString() : written.error;
}

QString editSettingsLocked(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit)
{
    QString error;
    const auto lock = SettingsLock::take(settingsPath, &error);
    if (!lock)
        return error;
    return editSettingsFile(settingsPath, edit);
}

void carryLocationKeys(const QString &settingsPath, QJsonObject &object)
{
    const Read read = readObject(settingsPath);
    if (!read.unreadable.isEmpty())
        return;
    for (const QString &key : locationKeys()) {
        if (read.object.contains(key))
            object.insert(key, read.object.value(key));
        else
            object.remove(key);
    }
}

} // namespace tavern::locations
