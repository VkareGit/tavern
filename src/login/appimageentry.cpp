// SPDX-License-Identifier: GPL-3.0-or-later
// The AppImage's login entry and service file (appimageentry.h, which names
// the sources).
#include "appimageentry.h"

#include "callbackchannel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>

#include <cerrno>
#include <climits>
#include <cstring>

#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcEntry, "tavern.login.entry")

namespace tavern::login {

namespace {

QString systemText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

// A character that cannot stand in either file: a control character (line
// breaks among them) has no spelling in the service file and none that
// every launcher reads back in a desktop entry; and "%", which the Desktop
// Entry Specification spells "%%", but which GIO (GLib 2.86, own
// measurement) does not undo before it checks that the program exists, so
// it drops an entry whose program's path holds one.
bool writable(const QString &argument)
{
    if (argument.isEmpty())
        return false;
    for (const QChar c : argument) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f || c == u'%')
            return false;
    }
    return true;
}

// The Exec line's words after the program, by way of start: the D-Bus one
// gets no address in its arguments (dbusactivation.h).
QStringList programWords(const QString &image, bool extractAndRun)
{
    QStringList words;
    if (extractAndRun)
        words << QStringLiteral("env") << QStringLiteral("APPIMAGE_EXTRACT_AND_RUN=1");
    words << image;
    return words;
}

// A desktop entry's string value with the file's escapes (only a backslash
// can occur: control characters were refused).
QString escapeString(const QString &value)
{
    QString out = value;
    out.replace(u'\\', QStringLiteral("\\\\"));
    return out;
}

QString unescapeString(const QString &value)
{
    QString out;
    out.reserve(value.size());
    for (qsizetype i = 0; i < value.size(); ++i) {
        if (value.at(i) == u'\\' && i + 1 < value.size()) {
            const QChar next = value.at(++i);
            out += next == u's' ? QChar(u' ') : next == u'n' ? QChar(u'\n') : next == u't' ? QChar(u'\t') : next == u'r' ? QChar(u'\r') : next;
        } else {
            out += value.at(i);
        }
    }
    return out;
}

// Reads a regular file at `path` without following a link; `regular` is
// false when something else is there.
bool readRegular(const QString &path, QByteArray *bytes, bool *exists, bool *regular)
{
    *exists = false;
    *regular = false;
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT)
            return true;
        *exists = true;
        return false;
    }
    *exists = true;
    struct stat info{};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > 64 * 1024) {
        ::close(fd);
        return false;
    }
    *regular = true;
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFile::AutoCloseHandle)) {
        ::close(fd);
        return false;
    }
    *bytes = file.readAll();
    return true;
}

bool hasMarker(const QByteArray &bytes)
{
    const QByteArray marker(appImageEntryMarker);
    for (const QByteArray &line : bytes.split('\n')) {
        if (line == marker)
            return true;
    }
    return false;
}

QString namedImageOf(const QByteArray &entry)
{
    const QByteArray key = QByteArray(appImageKey) + '=';
    for (const QByteArray &line : entry.split('\n')) {
        if (line.startsWith(key))
            return unescapeString(QString::fromUtf8(line.mid(key.size())));
    }
    return {};
}

struct Present {
    AppImageEntries::File state = AppImageEntries::File::Absent;
    QByteArray bytes;
};

Present look(const QString &path, const QByteArray &expected)
{
    Present present;
    bool exists = false;
    bool regular = false;
    const bool read = readRegular(path, &present.bytes, &exists, &regular);
    if (!exists)
        return present;
    if (!read || !regular || !hasMarker(present.bytes)) {
        present.state = AppImageEntries::File::Foreign;
        return present;
    }
    present.state = !expected.isEmpty() && present.bytes == expected ? AppImageEntries::File::Current : AppImageEntries::File::Stale;
    return present;
}

bool syncDirectory(const QString &directory)
{
    const int fd = ::open(QFile::encodeName(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool synced = ::fsync(fd) == 0;
    ::close(fd);
    return synced;
}

// Writes `bytes` at `path` through a temporary file in the same directory:
// where nothing is, only if still nothing is there at the end
// (RENAME_NOREPLACE); over Tavern's own file otherwise. `foreign` is set
// when what is there turned out not to be Tavern's.
bool writeAtomically(const QString &path, const QByteArray &bytes, bool replace, QString *error, bool *foreign)
{
    *foreign = false;
    const QString directory = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(directory)) {
        *error = QStringLiteral("cannot create %1").arg(directory);
        return false;
    }
    QByteArray pattern = QFile::encodeName(directory + QStringLiteral("/.") + QFileInfo(path).fileName() + QStringLiteral(".XXXXXX"));
    const int fd = ::mkostemp(pattern.data(), O_CLOEXEC);
    if (fd < 0) {
        *error = QStringLiteral("cannot write in %1: %2").arg(directory, systemText(errno));
        return false;
    }
    const auto failWith = [&](const QString &what) {
        const int why = errno;
        ::close(fd);
        ::unlink(pattern.constData());
        *error = QStringLiteral("%1 %2: %3").arg(what, path, systemText(why));
        return false;
    };
    qsizetype done = 0;
    while (done < bytes.size()) {
        const ssize_t wrote = ::write(fd, bytes.constData() + done, size_t(bytes.size() - done));
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return failWith(QStringLiteral("cannot write"));
        done += wrote;
    }
    if (::fchmod(fd, 0644) != 0)
        return failWith(QStringLiteral("cannot set the permissions of"));
    if (::fsync(fd) != 0)
        return failWith(QStringLiteral("cannot flush"));
    ::close(fd);
    const QByteArray target = QFile::encodeName(path);
    int renamed = 0;
    if (replace) {
        // Still Tavern's, checked as late as possible.
        if (look(path, {}).state == AppImageEntries::File::Foreign) {
            ::unlink(pattern.constData());
            *foreign = true;
            return false;
        }
        renamed = ::rename(pattern.constData(), target.constData());
    } else {
        renamed = ::renameat2(AT_FDCWD, pattern.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE);
        if (renamed != 0 && errno == EEXIST) {
            ::unlink(pattern.constData());
            *foreign = true;
            return false;
        }
    }
    if (renamed != 0) {
        const int why = errno;
        ::unlink(pattern.constData());
        *error = QStringLiteral("cannot put %1 in place: %2").arg(path, systemText(why));
        return false;
    }
    syncDirectory(directory);
    return true;
}

} // namespace

QString appImageFrom(const QString &image, const QString &appDir, const QString &program, QString *why)
{
    const auto refuse = [why](const char *reason) {
        if (why)
            *why = QString::fromLatin1(reason);
        return QString();
    };
    if (image.isEmpty() && appDir.isEmpty())
        return refuse("not started from an AppImage");
    if (!QDir::isAbsolutePath(image) || !QDir::isAbsolutePath(appDir))
        return refuse("APPIMAGE or APPDIR is not an absolute path");
    const QString dir = QFileInfo(appDir).canonicalFilePath();
    const QString self = QFileInfo(program).canonicalFilePath();
    if (dir.isEmpty() || self.isEmpty() || !self.startsWith(dir + u'/'))
        return refuse("the program does not run from APPDIR (the variables belong to another AppImage)");
    const QFileInfo file(image);
    const QString canonical = file.canonicalFilePath();
    if (canonical.isEmpty() || !QFileInfo(canonical).isFile())
        return refuse("APPIMAGE does not name a file");
    QFile header(canonical);
    if (!header.open(QIODevice::ReadOnly))
        return refuse("APPIMAGE cannot be read");
    const QByteArray start = header.read(11);
    if (start.size() != 11 || !start.startsWith("\x7f" "ELF") || start.mid(8, 3) != QByteArray("AI\x02", 3))
        return refuse("APPIMAGE is not a type 2 AppImage");
    if (why)
        why->clear();
    return canonical;
}

QString runningAppImage()
{
    char buffer[PATH_MAX];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    if (length <= 0)
        return {};
    QString why;
    const QString image = appImageFrom(qEnvironmentVariable("APPIMAGE"), qEnvironmentVariable("APPDIR"),
                                       QFile::decodeName(QByteArray(buffer, length)), &why);
    if (image.isEmpty() && qEnvironmentVariableIsSet("APPIMAGE"))
        qCInfo(lcEntry).noquote() << "not treated as running from an AppImage:" << why;
    return image;
}

std::optional<bool> onFuse(const QString &path)
{
    struct statfs where{};
    if (path.isEmpty() || ::statfs(QFile::encodeName(path).constData(), &where) != 0)
        return std::nullopt;
    // FUSE_SUPER_MAGIC (linux/magic.h).
    return where.f_type == 0x65735546;
}

bool extractedAndRunFrom(const QString &image, const QString &appDir, bool variableSet, std::optional<bool> appDirOnFuse)
{
    if (image.isEmpty())
        return false;
    if (appDirOnFuse)
        return !*appDirOnFuse;
    return variableSet || QFileInfo(QDir::cleanPath(appDir)).fileName().startsWith(QLatin1String("appimage_extracted_"));
}

bool runningExtractedAndRun()
{
    const QString appDir = qEnvironmentVariable("APPDIR");
    return extractedAndRunFrom(runningAppImage(), appDir, qEnvironmentVariableIsSet("APPIMAGE_EXTRACT_AND_RUN"), onFuse(appDir));
}

QString installedAppImagePath(const QString &home)
{
    return QDir::cleanPath(home) + QStringLiteral("/.local/lib/tavern/Tavern.AppImage");
}

QString loginAppImageFrom(const QString &running, const QString &installed)
{
    if (running.isEmpty() || installed.isEmpty())
        return running;
    const QString copy = QFileInfo(installed).canonicalFilePath();
    if (copy.isEmpty() || copy == running || !QFileInfo(copy).isFile() || !QFileInfo(copy).isExecutable())
        return running;
    QFile header(copy);
    if (!header.open(QIODevice::ReadOnly))
        return running;
    const QByteArray start = header.read(11);
    if (start.size() != 11 || !start.startsWith("\x7f" "ELF") || start.mid(8, 3) != QByteArray("AI\x02", 3))
        return running;
    return copy;
}

QString loginAppImage()
{
    return loginAppImageFrom(runningAppImage(), installedAppImagePath(QDir::homePath()));
}

QString userDataHome()
{
    const QString set = qEnvironmentVariable("XDG_DATA_HOME");
    if (QDir::isAbsolutePath(set))
        return QDir::cleanPath(set);
    return QDir::homePath() + QStringLiteral("/.local/share");
}

QStringList systemDataDirs()
{
    const QString set = qEnvironmentVariable("XDG_DATA_DIRS");
    return (set.isEmpty() ? QStringLiteral("/usr/local/share:/usr/share") : set).split(u':', Qt::SkipEmptyParts);
}

bool desktopEntryExists(const QString &dataHome, const QStringList &dataDirs, const QString &id)
{
    for (const QString &dir : QStringList{dataHome} + dataDirs) {
        if (QFileInfo::exists(dir + QStringLiteral("/applications/") + id))
            return true;
    }
    return false;
}

QString appImageDesktopPath(const QString &dataHome)
{
    return dataHome + QStringLiteral("/applications/") + QLatin1String(loginDesktopId);
}

QString appImageServicePath(const QString &dataHome)
{
    return dataHome + QStringLiteral("/dbus-1/services/") + QLatin1String(loginServiceName) + QStringLiteral(".service");
}

QString desktopExecArgument(const QString &argument)
{
    if (!writable(argument))
        return {};
    static const QString reserved = QStringLiteral(" \t\n\"'\\><~|&;$*?#()`");
    bool quote = false;
    for (const QChar c : argument)
        quote = quote || reserved.contains(c);
    QString word;
    if (quote) {
        word += u'"';
        for (const QChar c : argument) {
            if (c == u'"' || c == u'`' || c == u'$' || c == u'\\')
                word += u'\\';
            word += c;
        }
        word += u'"';
    } else {
        word = argument;
    }
    return escapeString(word);
}

QString serviceExecArgument(const QString &argument)
{
    if (!writable(argument))
        return {};
    QString word = argument;
    word.replace(u'\'', QStringLiteral("'\\''"));
    word = u'\'' + word + u'\'';
    word.replace(u'\\', QStringLiteral("\\\\"));
    return word;
}

QByteArray appImageDesktopEntry(const QString &image, bool extractAndRun)
{
    QStringList exec;
    for (const QString &word : programWords(image, extractAndRun)) {
        const QString written = desktopExecArgument(word);
        if (written.isEmpty())
            return {};
        exec << written;
    }
    // The same keys as the entry a package installs
    // (src/login/local.tavern.Login.desktop; tests/login compares them), with
    // Exec naming the image.
    QByteArray entry;
    entry += "[Desktop Entry]\n";
    entry += appImageEntryMarker;
    entry += "\n# The login's way back for the Tavern AppImage named below (src/login/appimageentry.h).\n"
             "Type=Application\n"
             "Name=Tavern login\n"
             "Comment=Finishes a Battle.net login started in Tavern\n";
    entry += "Exec=" + exec.join(u' ').toUtf8() + " login --callback %u\n";
    entry += "DBusActivatable=true\n"
             "Icon=tavern\n"
             "Terminal=false\n"
             "NoDisplay=true\n"
             "MimeType=x-scheme-handler/blizzard-hearthstone;x-scheme-handler/wtcg;\n";
    entry += QByteArray(appImageKey) + '=' + escapeString(image).toUtf8() + '\n';
    return entry;
}

QByteArray appImageServiceFile(const QString &image, bool extractAndRun)
{
    QStringList exec;
    for (const QString &word : programWords(image, extractAndRun)) {
        const QString written = serviceExecArgument(word);
        if (written.isEmpty())
            return {};
        exec << written;
    }
    QByteArray file;
    file += appImageEntryMarker;
    file += "\n# Started by the session bus for the Tavern AppImage named here (src/login/appimageentry.h).\n"
            "[D-BUS Service]\n";
    file += "Name=" + QByteArray(loginServiceName) + '\n';
    file += "Exec=" + exec.join(u' ').toUtf8() + " login --dbus-activated\n";
    return file;
}

bool AppImageEntries::anyOurs() const
{
    const auto ours = [](File file) { return file == File::Current || file == File::Stale; };
    return ours(desktop) || ours(service);
}

bool AppImageEntries::working() const
{
    if (imageRuns)
        return desktop == File::Current && service == File::Current;
    // No image runs: Tavern's files work when they belong together and the
    // image they name is there (Stale here only says "not for this image").
    return desktop == File::Stale && service == File::Stale && namedImageExists;
}

bool AppImageEntries::stale() const
{
    return anyOurs() && !working();
}

AppImageEntries inspectAppImageEntries(const QString &dataHome, const QString &image, bool extractAndRun)
{
    AppImageEntries entries;
    entries.imageRuns = !image.isEmpty();
    const Present desktop = look(appImageDesktopPath(dataHome), image.isEmpty() ? QByteArray() : appImageDesktopEntry(image, extractAndRun));
    entries.desktop = desktop.state;
    if (desktop.state == AppImageEntries::File::Current || desktop.state == AppImageEntries::File::Stale) {
        entries.namedImage = namedImageOf(desktop.bytes);
        const QFileInfo named(entries.namedImage);
        entries.namedImageExists = !entries.namedImage.isEmpty() && named.isFile() && named.isExecutable();
    }
    QByteArray expectedService;
    if (!image.isEmpty())
        expectedService = appImageServiceFile(image, extractAndRun);
    const Present service = look(appImageServicePath(dataHome), expectedService);
    entries.service = service.state;
    // With no image running, Tavern's service file still has to be the one
    // its entry asks for, or the two do not belong together.
    if (image.isEmpty() && entries.service == AppImageEntries::File::Stale && entries.desktop == AppImageEntries::File::Stale
        && service.bytes != appImageServiceFile(entries.namedImage, desktop.bytes.contains("Exec=env APPIMAGE_EXTRACT_AND_RUN=1 ")))
        entries.namedImageExists = false;
    return entries;
}

EntryChange writeAppImageEntries(const QString &dataHome, const QString &image, bool extractAndRun)
{
    EntryChange change;
    const QByteArray entry = appImageDesktopEntry(image, extractAndRun);
    const QByteArray service = appImageServiceFile(image, extractAndRun);
    if (entry.isEmpty() || service.isEmpty()) {
        change.error = QStringLiteral("the AppImage's path %1 holds a line break or a %, which a desktop entry cannot carry so "
                                      "that every launcher reads it back; rename or move the image").arg(image);
        return change;
    }
    const AppImageEntries now = inspectAppImageEntries(dataHome, image, extractAndRun);
    if (now.service == AppImageEntries::File::Foreign) {
        change.foreignPath = appImageServicePath(dataHome);
        return change;
    }
    if (now.desktop == AppImageEntries::File::Foreign) {
        change.foreignPath = appImageDesktopPath(dataHome);
        return change;
    }
    const struct {
        QString path;
        const QByteArray &bytes;
        AppImageEntries::File state;
    } files[] = {{appImageServicePath(dataHome), service, now.service}, {appImageDesktopPath(dataHome), entry, now.desktop}};
    for (const auto &file : files) {
        if (file.state == AppImageEntries::File::Current)
            continue;
        bool foreign = false;
        if (!writeAtomically(file.path, file.bytes, file.state == AppImageEntries::File::Stale, &change.error, &foreign)) {
            if (foreign)
                change.foreignPath = file.path;
            return change;
        }
        change.changed << file.path;
    }
    if (!change.changed.isEmpty())
        qCInfo(lcEntry).noquote() << "wrote the login entry for the AppImage" << image << "in" << dataHome;
    change.ok = true;
    return change;
}

EntryChange removeAppImageEntries(const QString &dataHome)
{
    EntryChange change;
    for (const QString &path : {appImageDesktopPath(dataHome), appImageServicePath(dataHome)}) {
        const AppImageEntries::File state = look(path, {}).state;
        if (state == AppImageEntries::File::Absent)
            continue;
        if (state == AppImageEntries::File::Foreign) {
            if (change.foreignPath.isEmpty())
                change.foreignPath = path;
            continue;
        }
        if (::unlink(QFile::encodeName(path).constData()) != 0 && errno != ENOENT) {
            change.error = QStringLiteral("cannot remove %1: %2").arg(path, systemText(errno));
            return change;
        }
        syncDirectory(QFileInfo(path).absolutePath());
        change.changed << path;
    }
    if (!change.changed.isEmpty())
        qCInfo(lcEntry).noquote() << "removed the AppImage's login entry from" << dataHome;
    change.ok = true;
    return change;
}

bool reloadBusServices(const QString &address)
{
    const QString name = QStringLiteral("tavern-login-entry-reload");
    QDBusConnection bus = address.isEmpty() ? QDBusConnection::sessionBus() : QDBusConnection::connectToBus(address, name);
    bool reloaded = false;
    if (bus.isConnected()) {
        const QDBusMessage reply = bus.call(QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                                                                           QStringLiteral("org.freedesktop.DBus"), QStringLiteral("ReloadConfig")),
                                            QDBus::Block, 5000);
        reloaded = reply.type() == QDBusMessage::ReplyMessage;
        if (!reloaded)
            qCInfo(lcEntry).noquote() << "the session bus did not reload its services:" << reply.errorMessage();
    }
    if (!address.isEmpty())
        QDBusConnection::disconnectFromBus(name);
    return reloaded;
}

} // namespace tavern::login
