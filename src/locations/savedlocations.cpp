// SPDX-License-Identifier: GPL-3.0-or-later
#include "savedlocations.h"

#include "atomicfile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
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
    static const QStringList keys{QStringLiteral("tavernFolder"), QStringLiteral("locations"), QStringLiteral("folderMove"),
                                  QStringLiteral("storeFrom")};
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

QJsonObject MoveRecord::toJson() const
{
    return QJsonObject{{QStringLiteral("id"), id},
                       {QStringLiteral("from"), from},
                       {QStringLiteral("to"), to},
                       {QStringLiteral("method"), method == Method::Rename ? QStringLiteral("rename") : QStringLiteral("copy")},
                       {QStringLiteral("createdTarget"), createdTarget},
                       {QStringLiteral("fromDevice"), QString::number(fromDevice)},
                       {QStringLiteral("fromInode"), QString::number(fromInode)}};
}

std::optional<MoveRecord> MoveRecord::fromJson(const QJsonObject &object)
{
    MoveRecord record;
    const QString method = object.value(QStringLiteral("method")).toString();
    if (!usablePath(object.value(QStringLiteral("from"))) || !usablePath(object.value(QStringLiteral("to")))
        || (method != QLatin1String("rename") && method != QLatin1String("copy")) || !object.value(QStringLiteral("id")).isString())
        return std::nullopt;
    bool deviceOk = false, inodeOk = false;
    record.fromDevice = object.value(QStringLiteral("fromDevice")).toString().toULongLong(&deviceOk);
    record.fromInode = object.value(QStringLiteral("fromInode")).toString().toULongLong(&inodeOk);
    if (!deviceOk || !inodeOk)
        return std::nullopt;
    record.id = object.value(QStringLiteral("id")).toString();
    record.from = QDir::cleanPath(object.value(QStringLiteral("from")).toString());
    record.to = QDir::cleanPath(object.value(QStringLiteral("to")).toString());
    record.method = method == QLatin1String("rename") ? Method::Rename : Method::Copy;
    record.createdTarget = object.value(QStringLiteral("createdTarget")).toBool();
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

QString editSettingsFile(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit)
{
    Read read = readObject(settingsPath);
    if (!read.unreadable.isEmpty())
        return QStringLiteral("%1; Tavern leaves it as it is").arg(read.unreadable);
    edit(read.object);
    const QString directory = QFileInfo(settingsPath).absolutePath();
    if (!QDir().mkpath(directory))
        return QStringLiteral("cannot create %1").arg(directory);
    const QByteArray bytes = QJsonDocument(read.object).toJson(QJsonDocument::Indented);
    const auto written = game::writeFileAtomically(
        settingsPath, std::span(reinterpret_cast<const unsigned char *>(bytes.constData()), std::size_t(bytes.size())), 0600);
    return written ? QString() : written.failure().message;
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
