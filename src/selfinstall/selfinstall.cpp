// SPDX-License-Identifier: GPL-3.0-or-later
// Installing and removing a Tavern that runs from an AppImage
// (selfinstall.h, which names the sources).
#include "selfinstall.h"

#include "appimageentry.h"
#include "dirhandle.h"
#include "gameremoval.h"
#include "version.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QProcess>
#include <QStandardPaths>

#include <algorithm>
#include <csignal>
#include <cstring>
#include <memory>
#include <optional>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcSelf, "tavern.selfinstall")

namespace tavern::selfinstall {

namespace {

constexpr char partSuffix[] = ".tavern-part";
// The first comment line of the launcher entry Tavern writes; an entry
// without it at that name is not Tavern's.
constexpr char entryMarker[] = "# Written by Tavern when it installed itself from its AppImage (tavern-self-install); Tavern replaces or removes this file.";
// The icon files an image carries (packaging/appimage/build-inside.sh), as
// <size directory>/apps/tavern.<ext> below usr/share/icons/hicolor.
constexpr const char *iconSizes[] = {"16x16", "24x24", "32x32", "48x48", "64x64", "128x128", "256x256", "512x512", "scalable"};

QString xdg(const char *variable, const QString &home, const char *fallback)
{
    const QString set = qEnvironmentVariable(variable);
    if (QDir::isAbsolutePath(set))
        return QDir::cleanPath(set);
    return home + u'/' + QLatin1String(fallback);
}

QString canonical(const QString &path)
{
    const QString resolved = QFileInfo(path).canonicalFilePath();
    return resolved.isEmpty() ? QDir::cleanPath(path) : resolved;
}

QByteArray sha256Of(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

// lstat(2); false when nothing is there.
bool lstatOf(const QString &path, struct stat *status)
{
    return ::lstat(QFile::encodeName(path).constData(), status) == 0;
}

// The SHA-256 of a regular file reached without following a link at its
// last component; empty when it is not one or cannot be read.
QByteArray sha256OfFile(const QString &path)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return {};
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) {
        ::close(fd);
        return {};
    }
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFile::AutoCloseHandle)) {
        ::close(fd);
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
        return {};
    return hash.result().toHex();
}

// The bytes of a small regular file (a launcher entry, an icon); nullopt
// when it is not one.
std::optional<QByteArray> smallFile(const QString &path)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return std::nullopt;
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_size > 16 * 1024 * 1024) {
        ::close(fd);
        return std::nullopt;
    }
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFile::AutoCloseHandle)) {
        ::close(fd);
        return std::nullopt;
    }
    return file.readAll();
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

QString systemText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

// --- the record --------------------------------------------------------------

struct Recorded {
    QString path;
    QByteArray sha256;
    // What Tavern wrote there before (an older install, or the one this
    // install replaces): also Tavern's.
    QList<QByteArray> previous;
    bool accepts(const QByteArray &sum) const { return !sum.isEmpty() && (sum == sha256 || previous.contains(sum)); }
};

struct Manifest {
    QString state; // "installing", "installed", "removing"
    QString version;
    bool extractAndRun = false;
    Recorded copy;
    // The copy as it was put in place: its identity, compared cheaply by
    // status() instead of reading 150 MB.
    qint64 copySize = -1;
    qint64 copyInode = -1;
    qint64 copyDevice = -1;
    qint64 copyChanged = -1;
    QList<Recorded> files;
    bool loginEntries = false;
    QString command;
    QString commandTarget;
    // Directories this install made (they were not there before it), and
    // whether the applications directory's mimeinfo.cache was made by its
    // update-desktop-database: a removal takes them away again when nothing
    // else is in them.
    QStringList createdDirectories;
    bool createdMimeCache = false;

    QJsonObject toJson() const
    {
        const auto recorded = [](const Recorded &r) {
            QJsonArray previous;
            for (const QByteArray &sum : r.previous)
                previous.append(QString::fromLatin1(sum));
            QJsonObject object{{QStringLiteral("path"), r.path}, {QStringLiteral("sha256"), QString::fromLatin1(r.sha256)}};
            if (!previous.isEmpty())
                object.insert(QStringLiteral("previous"), previous);
            return object;
        };
        QJsonObject copyObject = recorded(copy);
        if (copySize >= 0) {
            copyObject.insert(QStringLiteral("size"), copySize);
            copyObject.insert(QStringLiteral("inode"), copyInode);
            copyObject.insert(QStringLiteral("device"), copyDevice);
            copyObject.insert(QStringLiteral("changed"), copyChanged);
        }
        QJsonArray list;
        for (const Recorded &file : files)
            list.append(recorded(file));
        QJsonObject object{{QStringLiteral("format"), 1},
                           {QStringLiteral("state"), state},
                           {QStringLiteral("version"), version},
                           {QStringLiteral("extractAndRun"), extractAndRun},
                           {QStringLiteral("copy"), copyObject},
                           {QStringLiteral("files"), list},
                           {QStringLiteral("loginEntries"), loginEntries}};
        if (!command.isEmpty())
            object.insert(QStringLiteral("command"), QJsonObject{{QStringLiteral("path"), command}, {QStringLiteral("target"), commandTarget}});
        object.insert(QStringLiteral("createdDirectories"), QJsonArray::fromStringList(createdDirectories));
        object.insert(QStringLiteral("createdMimeCache"), createdMimeCache);
        return object;
    }

    static std::optional<Manifest> fromJson(const QJsonObject &object)
    {
        if (object.value(QStringLiteral("format")).toInt() != 1)
            return std::nullopt;
        const auto recorded = [](const QJsonObject &o) {
            Recorded r;
            r.path = o.value(QStringLiteral("path")).toString();
            r.sha256 = o.value(QStringLiteral("sha256")).toString().toLatin1();
            for (const QJsonValue sum : o.value(QStringLiteral("previous")).toArray())
                r.previous.append(sum.toString().toLatin1());
            return r;
        };
        Manifest m;
        m.state = object.value(QStringLiteral("state")).toString();
        m.version = object.value(QStringLiteral("version")).toString();
        m.extractAndRun = object.value(QStringLiteral("extractAndRun")).toBool();
        const QJsonObject copy = object.value(QStringLiteral("copy")).toObject();
        m.copy = recorded(copy);
        m.copySize = copy.value(QStringLiteral("size")).toInteger(-1);
        m.copyInode = copy.value(QStringLiteral("inode")).toInteger(-1);
        m.copyDevice = copy.value(QStringLiteral("device")).toInteger(-1);
        m.copyChanged = copy.value(QStringLiteral("changed")).toInteger(-1);
        for (const QJsonValue file : object.value(QStringLiteral("files")).toArray())
            m.files.append(recorded(file.toObject()));
        m.loginEntries = object.value(QStringLiteral("loginEntries")).toBool();
        const QJsonObject command = object.value(QStringLiteral("command")).toObject();
        m.command = command.value(QStringLiteral("path")).toString();
        m.commandTarget = command.value(QStringLiteral("target")).toString();
        for (const QJsonValue directory : object.value(QStringLiteral("createdDirectories")).toArray())
            m.createdDirectories.append(directory.toString());
        m.createdMimeCache = object.value(QStringLiteral("createdMimeCache")).toBool();
        if (m.state.isEmpty() || m.copy.path.isEmpty())
            return std::nullopt;
        return m;
    }

    Recorded *file(const QString &path)
    {
        for (Recorded &r : files)
            if (r.path == path)
                return &r;
        return nullptr;
    }
};

// Only paths this code itself would write: a record changed by hand cannot
// send a removal elsewhere.
bool expectedPath(const Places &places, const QString &path)
{
    if (path == places.copyPath() || path == places.desktopPath() || path == places.commandPath())
        return true;
    for (const char *size : iconSizes)
        for (const char *ext : {"png", "svg"})
            if (path == places.iconsRoot() + u'/' + QLatin1String(size) + QStringLiteral("/apps/tavern.") + QLatin1String(ext))
                return true;
    return false;
}

// Every directory an install may have to make, deepest first.
QStringList directoriesOf(const Places &places)
{
    QStringList all;
    const auto upTo = [&](QString path, const QString &stop) {
        while (path.size() > stop.size() && path.startsWith(stop + u'/')) {
            if (!all.contains(path))
                all.append(path);
            path = QFileInfo(path).absolutePath();
        }
    };
    upTo(places.copyDirectory(), places.home);
    for (const char *size : iconSizes)
        upTo(places.iconsRoot() + u'/' + QLatin1String(size) + QStringLiteral("/apps"), places.home);
    upTo(places.dataHome + QStringLiteral("/applications"), places.home);
    upTo(places.dataHome + QStringLiteral("/dbus-1/services"), places.home);
    upTo(QFileInfo(places.manifestPath()).absolutePath(), places.home);
    std::sort(all.begin(), all.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    return all;
}

std::optional<Manifest> readManifest(const Places &places, bool *damaged = nullptr)
{
    if (damaged)
        *damaged = false;
    const auto bytes = smallFile(places.manifestPath());
    if (!bytes)
        return std::nullopt;
    auto manifest = Manifest::fromJson(QJsonDocument::fromJson(*bytes).object());
    bool fine = manifest && manifest->copy.path == places.copyPath()
             && (manifest->command.isEmpty() || manifest->command == places.commandPath());
    if (manifest)
        for (const Recorded &file : manifest->files)
            fine = fine && expectedPath(places, file.path) && file.path != places.copyPath() && file.path != places.commandPath();
    if (manifest) {
        const QStringList known = directoriesOf(places);
        for (const QString &directory : manifest->createdDirectories)
            fine = fine && known.contains(directory);
    }
    if (!fine) {
        if (damaged)
            *damaged = true;
        return std::nullopt;
    }
    return manifest;
}

QString writeManifest(const Places &places, const Manifest &manifest)
{
    const QString directory = QFileInfo(places.manifestPath()).absolutePath();
    if (!QDir().mkpath(directory))
        return QStringLiteral("cannot create %1").arg(directory);
    auto dir = fs::openDirectory(directory, true);
    if (!dir)
        return dir.error().message;
    const auto written = fs::writeAtomicallyAt(dir->get(), QFile::encodeName(QFileInfo(places.manifestPath()).fileName()),
                                               QJsonDocument(manifest.toJson()).toJson(QJsonDocument::Indented), 0644,
                                               places.manifestPath());
    return written ? QString() : written.error().message;
}

// --- the launcher entry ------------------------------------------------------

// The launcher entry for the copy: the image's own entry
// (usr/share/applications/tavern.desktop in the image, as
// packaging/appimage/build-inside.sh puts pkgbuild/tavern.desktop there),
// its keys kept and its translations with them, with Exec and TryExec
// naming the copy. An image without one gets the plain keys.
QByteArray launcherEntry(const QString &copy, bool extractAndRun, const QString &appDir)
{
    QStringList exec;
    if (extractAndRun)
        exec << QStringLiteral("env") << QStringLiteral("APPIMAGE_EXTRACT_AND_RUN=1");
    exec << copy;
    for (QString &word : exec) {
        word = login::desktopExecArgument(word);
        if (word.isEmpty())
            return {};
    }
    QString tryExec = copy;
    tryExec.replace(u'\\', QStringLiteral("\\\\"));
    QList<QByteArray> keys;
    std::optional<QByteArray> own;
    if (!appDir.isEmpty()) {
        own = smallFile(appDir + QStringLiteral("/usr/share/applications/tavern.desktop"));
        if (!own)
            own = smallFile(appDir + QStringLiteral("/tavern.desktop"));
    }
    if (own) {
        bool inGroup = false;
        for (const QByteArray &line : own->split('\n')) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.startsWith('[')) {
                inGroup = trimmed == "[Desktop Entry]";
                continue;
            }
            if (!inGroup || trimmed.isEmpty() || trimmed.startsWith('#') || !trimmed.contains('='))
                continue;
            const QByteArray key = trimmed.left(trimmed.indexOf('=')).trimmed();
            if (key == "Exec" || key == "TryExec" || key == "DBusActivatable" || key.startsWith("X-Tavern-"))
                continue;
            keys << trimmed;
        }
    }
    if (keys.isEmpty())
        keys = {"Type=Application", "Name=Tavern", "GenericName=Hearthstone Launcher", "Comment=Install, update and start Hearthstone on Linux",
                "Icon=tavern", "Terminal=false", "Categories=Game;CardGame;", "StartupNotify=true", "StartupWMClass=tavern"};
    QByteArray entry;
    entry += "[Desktop Entry]\n";
    entry += entryMarker;
    entry += "\n# The Tavern installed from its AppImage at the path below (src/selfinstall/selfinstall.h).\n";
    for (const QByteArray &line : std::as_const(keys))
        entry += line + '\n';
    entry += "TryExec=" + tryExec.toUtf8() + '\n';
    entry += "Exec=" + exec.join(u' ').toUtf8() + '\n';
    entry += "X-Tavern-AppImage=" + tryExec.toUtf8() + '\n';
    return entry;
}

bool hasEntryMarker(const QByteArray &bytes)
{
    for (const QByteArray &line : bytes.split('\n'))
        if (line == entryMarker)
            return true;
    return false;
}

// The image's icons: target path -> bytes.
QList<std::pair<QString, QByteArray>> imageIcons(const Places &places, const QString &appDir)
{
    QList<std::pair<QString, QByteArray>> icons;
    if (appDir.isEmpty())
        return icons;
    for (const char *size : iconSizes) {
        for (const char *ext : {"png", "svg"}) {
            const QString relative = QLatin1String(size) + QStringLiteral("/apps/tavern.") + QLatin1String(ext);
            const auto bytes = smallFile(appDir + QStringLiteral("/usr/share/icons/hicolor/") + relative);
            if (bytes && !bytes->isEmpty())
                icons.append({places.iconsRoot() + u'/' + relative, *bytes});
        }
    }
    return icons;
}

// --- files -------------------------------------------------------------------

enum class Found { Absent, Ours, Foreign };

Found classifySmall(const QString &path, const Recorded *recorded, const QByteArray &wanted, bool markerCounts)
{
    struct stat status{};
    if (!lstatOf(path, &status))
        return Found::Absent;
    const auto bytes = smallFile(path);
    if (!bytes)
        return Found::Foreign;
    const QByteArray sum = sha256Of(*bytes);
    if (sum == sha256Of(wanted) || (recorded && recorded->accepts(sum)) || (markerCounts && hasEntryMarker(*bytes)))
        return Found::Ours;
    return Found::Foreign;
}

QString writeSmall(const QString &path, const QByteArray &bytes)
{
    const QString directory = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(directory))
        return QStringLiteral("cannot create %1").arg(directory);
    auto dir = fs::openDirectory(directory, true);
    if (!dir)
        return dir.error().message;
    const auto written = fs::writeAtomicallyAt(dir->get(), QFile::encodeName(QFileInfo(path).fileName()), bytes, 0644, path);
    return written ? QString() : written.error().message;
}

// Removes `path` when it is a regular file whose SHA-256 the record accepts.
// Returns Absent (nothing there), Ours (removed) or Foreign (left).
Found removeIfOurs(const QString &path, const Recorded &recorded, QString *error)
{
    struct stat status{};
    if (!lstatOf(path, &status))
        return Found::Absent;
    if (!S_ISREG(status.st_mode) || !recorded.accepts(sha256OfFile(path)))
        return Found::Foreign;
    if (::unlink(QFile::encodeName(path).constData()) != 0 && errno != ENOENT) {
        *error = QStringLiteral("cannot remove %1: %2").arg(path, systemText(errno));
        return Found::Foreign;
    }
    syncDirectory(QFileInfo(path).absolutePath());
    return Found::Ours;
}

// A part a killed write left beside one of Tavern's names.
void removePart(const QString &path)
{
    ::unlink(QFile::encodeName(path + QLatin1String(partSuffix)).constData());
}

// Copies `source` to `target` (absent or Tavern's) through a part file:
// mode 0755, flushed, compared byte for byte with the source, renamed.
QString copyImage(const QString &source, const QString &target, const QByteArray &expectedSum, const std::function<bool()> &stillOurs)
{
    const QString directory = QFileInfo(target).absolutePath();
    if (!QDir().mkpath(directory))
        return QStringLiteral("cannot create %1").arg(directory);
    const QByteArray part = QFile::encodeName(target + QLatin1String(partSuffix));
    ::unlink(part.constData());
    const int out = ::open(part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (out < 0)
        return QStringLiteral("cannot create %1: %2").arg(QFile::decodeName(part), systemText(errno));
    const auto fail = [&](const QString &what) {
        ::close(out);
        ::unlink(part.constData());
        return what;
    };
    QFile in(source);
    if (!in.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("cannot read %1: %2").arg(source, in.errorString()));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    for (;;) {
        const qint64 got = in.read(buffer.data(), buffer.size());
        if (got < 0)
            return fail(QStringLiteral("cannot read %1: %2").arg(source, in.errorString()));
        if (got == 0)
            break;
        hash.addData(QByteArrayView(buffer.constData(), got));
        qint64 done = 0;
        while (done < got) {
            const ssize_t wrote = ::write(out, buffer.constData() + done, size_t(got - done));
            if (wrote < 0 && errno == EINTR)
                continue;
            if (wrote <= 0)
                return fail(QStringLiteral("cannot write %1: %2").arg(QFile::decodeName(part), systemText(errno)));
            done += wrote;
        }
    }
    if (::fchmod(out, 0755) != 0)
        return fail(QStringLiteral("cannot set the mode of %1: %2").arg(QFile::decodeName(part), systemText(errno)));
    if (::fsync(out) != 0)
        return fail(QStringLiteral("cannot flush %1: %2").arg(QFile::decodeName(part), systemText(errno)));
    ::close(out);
    if (hash.result().toHex() != expectedSum) {
        ::unlink(part.constData());
        return QStringLiteral("%1 changed while it was being copied").arg(source);
    }
    // Byte for byte against the running image, read again from the disk.
    QFile written(QFile::decodeName(part));
    if (!written.open(QIODevice::ReadOnly) || !in.seek(0)) {
        ::unlink(part.constData());
        return QStringLiteral("cannot read back %1").arg(QFile::decodeName(part));
    }
    QByteArray theirs(1 << 20, Qt::Uninitialized);
    for (;;) {
        const qint64 a = in.read(buffer.data(), buffer.size());
        const qint64 b = written.read(theirs.data(), theirs.size());
        if (a != b || a < 0 || std::memcmp(buffer.constData(), theirs.constData(), size_t(a)) != 0) {
            ::unlink(part.constData());
            return QStringLiteral("the copy at %1 does not read back as %2").arg(target, source);
        }
        if (a == 0)
            break;
    }
    if (!stillOurs()) {
        ::unlink(part.constData());
        return QStringLiteral("a file Tavern did not write appeared at %1").arg(target);
    }
    if (::rename(part.constData(), QFile::encodeName(target).constData()) != 0) {
        const int why = errno;
        ::unlink(part.constData());
        return QStringLiteral("cannot put %1 in place: %2").arg(target, systemText(why));
    }
    syncDirectory(directory);
    return {};
}

void noteIdentity(Manifest &manifest)
{
    struct stat status{};
    if (!lstatOf(manifest.copy.path, &status))
        return;
    manifest.copySize = status.st_size;
    manifest.copyInode = qint64(status.st_ino);
    manifest.copyDevice = qint64(status.st_dev);
    manifest.copyChanged = qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec;
}

bool identityHolds(const Manifest &manifest)
{
    struct stat status{};
    if (manifest.copySize < 0 || !lstatOf(manifest.copy.path, &status) || !S_ISREG(status.st_mode))
        return false;
    return status.st_size == manifest.copySize && qint64(status.st_ino) == manifest.copyInode && qint64(status.st_dev) == manifest.copyDevice
        && qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec == manifest.copyChanged;
}

QString linkTarget(const QString &path)
{
    char buffer[4096];
    const ssize_t length = ::readlink(QFile::encodeName(path).constData(), buffer, sizeof buffer - 1);
    return length > 0 ? QFile::decodeName(QByteArray(buffer, length)) : QString();
}

// update-desktop-database(1) on the user's applications directory, and
// gtk-update-icon-cache(1) only where a cache is already there: a cache
// created in the user's hicolor directory would have to be kept up to date
// by every other program that adds an icon there. Missing tools are fine.
void refreshCaches(const Places &places)
{
    const auto run = [](const QString &tool, const QStringList &arguments) {
        const QString program = QStandardPaths::findExecutable(tool);
        if (program.isEmpty())
            return;
        QProcess process;
        process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        process.setStandardOutputFile(QProcess::nullDevice());
        process.start(program, arguments);
        if (!process.waitForFinished(15000))
            process.kill();
    };
    if (QFileInfo(places.dataHome + QStringLiteral("/applications")).isDir())
        run(QStringLiteral("update-desktop-database"), {QStringLiteral("-q"), places.dataHome + QStringLiteral("/applications")});
    if (QFileInfo::exists(places.iconsRoot() + QStringLiteral("/icon-theme.cache")))
        run(QStringLiteral("gtk-update-icon-cache"), {QStringLiteral("-q"), QStringLiteral("-t"), places.iconsRoot()});
}

QJsonArray array(const QStringList &list)
{
    return QJsonArray::fromStringList(list);
}

} // namespace

// --- places ------------------------------------------------------------------

Places Places::fromEnvironment()
{
    Places places;
    places.home = QDir::cleanPath(QDir::homePath());
    places.dataHome = xdg("XDG_DATA_HOME", places.home, ".local/share");
    places.dataDirs = login::systemDataDirs();
    places.configHome = xdg("XDG_CONFIG_HOME", places.home, ".config");
    places.stateHome = xdg("XDG_STATE_HOME", places.home, ".local/state");
    places.cacheHome = xdg("XDG_CACHE_HOME", places.home, ".cache");
    places.path = qEnvironmentVariable("PATH").split(u':', Qt::SkipEmptyParts);
    return places;
}

Places Places::under(const QString &home)
{
    Places places;
    places.home = QDir::cleanPath(home);
    places.dataHome = places.home + QStringLiteral("/.local/share");
    places.dataDirs = {places.home + QStringLiteral("/system/share")};
    places.configHome = places.home + QStringLiteral("/.config");
    places.stateHome = places.home + QStringLiteral("/.local/state");
    places.cacheHome = places.home + QStringLiteral("/.cache");
    places.path = {QStringLiteral("/usr/bin")};
    return places;
}

QString Places::copyDirectory() const
{
    return QFileInfo(copyPath()).absolutePath();
}
QString Places::copyPath() const
{
    return login::installedAppImagePath(home);
}
QString Places::desktopPath() const
{
    return dataHome + QStringLiteral("/applications/tavern.desktop");
}
QString Places::iconsRoot() const
{
    return dataHome + QStringLiteral("/icons/hicolor");
}
QString Places::commandDirectory() const
{
    return home + QStringLiteral("/.local/bin");
}
QString Places::commandPath() const
{
    return commandDirectory() + QStringLiteral("/tavern");
}
QString Places::manifestPath() const
{
    return stateHome + QStringLiteral("/tavern/self-install.json");
}

Running Running::fromProcess()
{
    Running running;
    running.image = login::runningAppImage();
    running.version = QString::fromLatin1(tavern::version);
    running.program = QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath();
    if (!running.image.isEmpty()) {
        running.appDir = canonical(qEnvironmentVariable("APPDIR"));
        running.extractAndRun = login::runningExtractedAndRun();
    }
    return running;
}

bool fromSystemPackage(const QString &program)
{
    return QDir::cleanPath(program).startsWith(QLatin1String("/usr/"));
}

QString notFromAppImageSentence(const Running &running)
{
    if (fromSystemPackage(running.program))
        return QStringLiteral("this Tavern was installed by your system's packages (it does not run from an AppImage); "
                              "your package manager installs and removes it");
    return QStringLiteral("this Tavern was built from the sources and runs from %1 (not from an AppImage); "
                          "it does not install or remove itself")
        .arg(running.program.isEmpty() ? QStringLiteral("its build directory") : QFileInfo(running.program).absolutePath());
}

bool isVersion(const QString &text)
{
    const QStringList parts = text.split(u'.');
    if (parts.size() != 3)
        return false;
    for (const QString &part : parts) {
        bool ok = false;
        part.toUInt(&ok);
        if (!ok || part.isEmpty() || (part.size() > 1 && part.startsWith(u'0')))
            return false;
    }
    return true;
}

int compareVersions(const QString &a, const QString &b)
{
    if (!isVersion(a) || !isVersion(b))
        return 0;
    const QStringList x = a.split(u'.');
    const QStringList y = b.split(u'.');
    for (int i = 0; i < 3; ++i) {
        const uint p = x.at(i).toUInt();
        const uint q = y.at(i).toUInt();
        if (p != q)
            return p < q ? -1 : 1;
    }
    return 0;
}

std::function<void(QStringView)> crashInjection()
{
    const QString spec = qEnvironmentVariable("TAVERN_CRASH_AT");
    if (spec.isEmpty())
        return {};
    const qsizetype colon = spec.indexOf(u':');
    const QString point = colon < 0 ? spec : spec.left(colon);
    const int at = colon < 0 ? 1 : spec.mid(colon + 1).toInt();
    auto count = std::make_shared<int>(0);
    return [point, at, count](QStringView name) {
        if (name == point && ++*count >= at)
            ::kill(::getpid(), SIGKILL);
    };
}

// --- status ------------------------------------------------------------------

Status inspect(const Places &places, const Running &running)
{
    Status status;
    status.runningImage = running.image;
    status.runningVersion = running.version;
    status.copyPath = places.copyPath();
    status.commandPath = places.commandPath();
    if (running.image.isEmpty())
        status.kind = fromSystemPackage(running.program) ? Status::Kind::Package : Status::Kind::Source;
    else if (canonical(running.image) == canonical(places.copyPath()))
        status.kind = Status::Kind::InstalledCopy;
    else
        status.kind = Status::Kind::OtherImage;

    struct stat copyStat{};
    const bool copyThere = lstatOf(places.copyPath(), &copyStat);
    const std::optional<Manifest> manifest = readManifest(places);
    if (manifest) {
        if (manifest->state != QLatin1String("installed")) {
            status.copy = Status::Copy::Unfinished;
        } else if (identityHolds(*manifest)) {
            status.copy = Status::Copy::Installed;
            status.copyVersion = manifest->version;
        } else {
            status.copy = Status::Copy::Changed;
            status.changed << places.copyPath();
        }
        for (const Recorded &file : manifest->files) {
            const auto bytes = smallFile(file.path);
            const bool holds = bytes && file.accepts(sha256Of(*bytes));
            if (file.path == places.desktopPath())
                status.entry = holds;
            else if (holds)
                ++status.icons;
            if (!holds && bytes)
                status.changed << file.path;
        }
        status.command = !manifest->command.isEmpty() && linkTarget(places.commandPath()) == manifest->commandTarget;
    } else if (copyThere) {
        status.copy = Status::Copy::Foreign;
    }
    const login::AppImageEntries login = login::inspectAppImageEntries(places.dataHome, {}, false);
    status.loginEntries = login.anyOurs() && canonical(login.namedImage) == canonical(places.copyPath());
    status.commandOnPath = places.path.contains(places.commandDirectory()) || places.path.contains(places.commandDirectory() + u'/');
    for (const QString &directory : places.path) {
        const QFileInfo candidate(directory + QStringLiteral("/tavern"));
        if (candidate.exists() && candidate.isExecutable()) {
            if (QDir::cleanPath(candidate.absoluteFilePath()) != places.commandPath() || !status.command)
                status.commandFirstOnPath = QDir::cleanPath(candidate.absoluteFilePath());
            break;
        }
    }
    for (const QString &directory : places.dataDirs) {
        const QString entry = QDir::cleanPath(directory + QStringLiteral("/applications/tavern.desktop"));
        if (QFileInfo::exists(entry)) {
            status.packageEntry = entry;
            break;
        }
    }
    if (status.kind == Status::Kind::OtherImage) {
        switch (status.copy) {
        case Status::Copy::None:
        case Status::Copy::Unfinished:
            status.offer = Status::Offer::Install;
            break;
        case Status::Copy::Installed:
            if (compareVersions(running.version, status.copyVersion) > 0)
                status.offer = Status::Offer::Update;
            break;
        case Status::Copy::Changed:
            // Gone (deleted by hand): installing again needs nothing more.
            if (!copyThere)
                status.offer = Status::Offer::Install;
            break;
        case Status::Copy::Foreign:
            break;
        }
    }
    return status;
}

QJsonObject Status::toJson() const
{
    const char *kindName = kind == Kind::Package         ? "package"
                         : kind == Kind::Source        ? "source"
                         : kind == Kind::InstalledCopy ? "installed-copy"
                                                       : "appimage";
    const char *copyName = copy == Copy::None ? "none" : copy == Copy::Installed ? "installed" : copy == Copy::Unfinished ? "unfinished"
                         : copy == Copy::Changed ? "changed" : "foreign";
    const char *offerName = offer == Offer::Install ? "install" : offer == Offer::Update ? "update" : "none";
    QJsonObject running{{QStringLiteral("kind"), QLatin1String(kindName)}, {QStringLiteral("version"), runningVersion}};
    if (!runningImage.isEmpty())
        running.insert(QStringLiteral("image"), runningImage);
    QJsonObject installed{{QStringLiteral("state"), QLatin1String(copyName)},
                          {QStringLiteral("path"), copyPath},
                          {QStringLiteral("entry"), entry},
                          {QStringLiteral("icons"), icons},
                          {QStringLiteral("loginEntry"), loginEntries}};
    if (!copyVersion.isEmpty())
        installed.insert(QStringLiteral("version"), copyVersion);
    QJsonObject commandObject{{QStringLiteral("path"), commandPath},
                              {QStringLiteral("ours"), command},
                              {QStringLiteral("onPath"), commandOnPath}};
    if (!commandFirstOnPath.isEmpty())
        commandObject.insert(QStringLiteral("firstOnPath"), commandFirstOnPath);
    QJsonObject json{{QStringLiteral("running"), running},
                     {QStringLiteral("installed"), installed},
                     {QStringLiteral("command"), commandObject},
                     {QStringLiteral("offer"), QLatin1String(offerName)},
                     {QStringLiteral("changedByHand"), array(changed)}};
    if (!packageEntry.isEmpty())
        json.insert(QStringLiteral("packageEntry"), packageEntry);
    return json;
}

QString Status::toText() const
{
    QStringList lines;
    switch (kind) {
    case Kind::Package:
        lines << QStringLiteral("this Tavern %1 was installed by your system's packages (it does not run from an AppImage)").arg(runningVersion);
        break;
    case Kind::Source:
        lines << QStringLiteral("this Tavern %1 was built from the sources (it does not run from an AppImage)").arg(runningVersion);
        break;
    case Kind::InstalledCopy:
        lines << QStringLiteral("this Tavern %1 runs from the installed copy %2").arg(runningVersion, runningImage);
        break;
    case Kind::OtherImage:
        lines << QStringLiteral("this Tavern %1 runs from the AppImage %2").arg(runningVersion, runningImage);
        break;
    }
    switch (copy) {
    case Copy::None:
        lines << QStringLiteral("not installed on this computer from an AppImage");
        break;
    case Copy::Installed:
        lines << QStringLiteral("installed: Tavern %1 at %2").arg(copyVersion, copyPath);
        lines << QStringLiteral("applications menu entry: %1; icons: %2; browser login entry: %3")
                     .arg(entry ? QStringLiteral("yes") : QStringLiteral("no"))
                     .arg(icons)
                     .arg(loginEntries ? QStringLiteral("yes") : QStringLiteral("no"));
        if (command)
            lines << QStringLiteral("command: %1%2").arg(commandPath, commandOnPath ? QString() : QStringLiteral(" (not on your PATH)"));
        break;
    case Copy::Unfinished:
        lines << QStringLiteral("an install or removal at %1 was stopped half way; run 'tavern self-install' or 'tavern self-uninstall' again")
                     .arg(copyPath);
        break;
    case Copy::Changed:
        lines << QStringLiteral("installed at %1, but the copy is gone or was replaced by hand").arg(copyPath);
        break;
    case Copy::Foreign:
        lines << QStringLiteral("%1 holds a file Tavern did not put there").arg(copyPath);
        break;
    }
    if (!commandFirstOnPath.isEmpty())
        lines << QStringLiteral("'tavern' typed in a terminal starts %1").arg(commandFirstOnPath);
    if (!packageEntry.isEmpty())
        lines << QStringLiteral("a package of Tavern is installed too (%1)").arg(packageEntry);
    for (const QString &path : changed)
        lines << QStringLiteral("changed by hand, left as it is: %1").arg(path);
    if (offer == Offer::Install)
        lines << QStringLiteral("'tavern self-install' installs this Tavern on the computer");
    else if (offer == Offer::Update)
        lines << QStringLiteral("'tavern self-install' updates the installed Tavern %1 to %2").arg(copyVersion, runningVersion);
    return lines.join(u'\n') + u'\n';
}

QJsonObject Outcome::toJson() const
{
    QJsonObject json{{QStringLiteral("ok"), ok},
                     {QStringLiteral("changed"), array(changed)},
                     {QStringLiteral("leftAlone"), array(leftAlone)},
                     {QStringLiteral("notes"), array(notes)},
                     {QStringLiteral("status"), status.toJson()}};
    if (!ok) {
        json.insert(QStringLiteral("error"), error);
        json.insert(QStringLiteral("kind"), kind);
    }
    return json;
}

QString Outcome::toText() const
{
    QStringList lines = notes;
    for (const QString &path : leftAlone)
        lines << QStringLiteral("left as it is (not what Tavern wrote): %1").arg(path);
    return lines.isEmpty() ? QString() : lines.join(u'\n') + u'\n';
}

// --- install -----------------------------------------------------------------

Outcome install(const Places &places, const Running &running, const Options &options)
{
    Outcome outcome;
    const auto visit = [&](QStringView point) {
        if (options.killPoint)
            options.killPoint(point);
    };
    const auto refuse = [&](const QString &kind, const QString &error) {
        outcome.kind = kind;
        outcome.error = error;
        outcome.status = inspect(places, running);
        return outcome;
    };
    if (running.image.isEmpty())
        return refuse(QStringLiteral("not-appimage"), notFromAppImageSentence(running));
    const QString copyPath = places.copyPath();
    const bool self = canonical(running.image) == canonical(copyPath);
    bool damaged = false;
    const std::optional<Manifest> old = readManifest(places, &damaged);
    if (damaged)
        qCWarning(lcSelf).noquote() << "the record" << places.manifestPath() << "is not one Tavern wrote; starting a new one";

    // The copy's place: free, Tavern's (the record accepts what is there),
    // or something else, which only --force replaces.
    const QByteArray sourceSum = sha256OfFile(running.image);
    if (sourceSum.isEmpty())
        return refuse(QStringLiteral("io"), QStringLiteral("cannot read the AppImage %1").arg(running.image));
    struct stat copyStat{};
    const bool copyThere = lstatOf(copyPath, &copyStat);
    QByteArray copySum;
    if (copyThere && !self)
        copySum = sha256OfFile(copyPath);
    if (copyThere && !self && copySum != sourceSum) {
        const bool ours = old && old->copy.accepts(copySum);
        if (!ours && !options.force)
            return refuse(QStringLiteral("foreign-copy"),
                          QStringLiteral("%1 holds a file Tavern did not put there (or one changed since); move it away, or run "
                                         "'tavern self-install --force' to replace it")
                              .arg(copyPath));
        if (ours && old->state == QLatin1String("installed") && compareVersions(running.version, old->version) < 0 && !options.force)
            return refuse(QStringLiteral("downgrade"),
                          QStringLiteral("the installed Tavern %1 is newer than this one (%2); 'tavern self-install --force' replaces it "
                                         "with this older one")
                              .arg(old->version, running.version));
    }

    // Everything to be written, recorded before the first write, so a
    // removal after a kill knows what is Tavern's.
    const QByteArray entry = launcherEntry(copyPath, running.extractAndRun, running.appDir);
    if (entry.isEmpty())
        return refuse(QStringLiteral("io"), QStringLiteral("the home folder's path %1 holds a line break or a %, which a launcher entry "
                                                           "cannot carry")
                                                .arg(places.home));
    const QList<std::pair<QString, QByteArray>> icons = imageIcons(places, running.appDir);
    Manifest next;
    next.state = QStringLiteral("installing");
    next.version = running.version;
    next.extractAndRun = running.extractAndRun;
    next.copy.path = copyPath;
    next.copy.sha256 = sourceSum;
    if (old) {
        next.copy.previous = old->copy.previous;
        if (!old->copy.sha256.isEmpty() && old->copy.sha256 != sourceSum)
            next.copy.previous.prepend(old->copy.sha256);
    }
    if (self && copySum.isEmpty())
        copySum = sourceSum;
    if (options.force && copyThere && !copySum.isEmpty() && copySum != sourceSum && !next.copy.previous.contains(copySum))
        next.copy.previous.append(copySum);
    const auto carry = [&](const QString &path, const QByteArray &bytes) {
        Recorded r;
        r.path = path;
        r.sha256 = sha256Of(bytes);
        if (old) {
            for (const Recorded &was : old->files) {
                if (was.path != path)
                    continue;
                r.previous = was.previous;
                if (was.sha256 != r.sha256)
                    r.previous.prepend(was.sha256);
            }
        }
        next.files.append(r);
    };
    carry(places.desktopPath(), entry);
    for (const auto &[path, bytes] : icons)
        carry(path, bytes);
    // Icons an older image had and this one has not stay recorded, so a
    // removal finds them.
    if (old)
        for (const Recorded &was : old->files)
            if (!next.file(was.path))
                next.files.append(was);
    next.loginEntries = true;
    if (old) {
        next.createdDirectories = old->createdDirectories;
        next.createdMimeCache = old->createdMimeCache;
    }
    for (const QString &directory : directoriesOf(places))
        if (!QFileInfo::exists(directory) && !next.createdDirectories.contains(directory))
            next.createdDirectories.append(directory);
    const QString mimeCache = places.dataHome + QStringLiteral("/applications/mimeinfo.cache");
    if (!QFileInfo::exists(mimeCache))
        next.createdMimeCache = true;
    const QString commandPath = places.commandPath();
    const bool commandWasOurs = old && !old->command.isEmpty() && linkTarget(commandPath) == old->commandTarget;
    struct stat commandStat{};
    const bool commandThere = lstatOf(commandPath, &commandStat);
    if (QFileInfo(places.commandDirectory()).isDir() && (!commandThere || commandWasOurs || linkTarget(commandPath) == copyPath)) {
        next.command = commandPath;
        next.commandTarget = copyPath;
    }
    if (const QString failed = writeManifest(places, next); !failed.isEmpty())
        return refuse(QStringLiteral("io"), failed);
    visit(u"self-install-recorded");

    // The copy.
    if (!self && copySum != sourceSum) {
        const QString failed = copyImage(running.image, copyPath, sourceSum, [&] {
            struct stat now{};
            if (!lstatOf(copyPath, &now))
                return true;
            const QByteArray sum = sha256OfFile(copyPath);
            return sum == sourceSum || next.copy.accepts(sum);
        });
        if (!failed.isEmpty())
            return refuse(QStringLiteral("io"), failed);
        outcome.changed << copyPath;
    }
    visit(u"self-install-copied");

    // The icons and the launcher entry.
    QStringList notOurs;
    for (const auto &[path, bytes] : icons) {
        removePart(path);
        switch (classifySmall(path, next.file(path), bytes, false)) {
        case Found::Foreign:
            notOurs << path;
            break;
        case Found::Absent:
        case Found::Ours:
            if (smallFile(path) != std::optional<QByteArray>(bytes)) {
                if (const QString failed = writeSmall(path, bytes); !failed.isEmpty())
                    return refuse(QStringLiteral("io"), failed);
                outcome.changed << path;
            }
            break;
        }
        visit(u"self-install-icon");
    }
    removePart(places.desktopPath());
    if (classifySmall(places.desktopPath(), next.file(places.desktopPath()), entry, true) == Found::Foreign) {
        notOurs << places.desktopPath();
    } else if (smallFile(places.desktopPath()) != std::optional<QByteArray>(entry)) {
        if (const QString failed = writeSmall(places.desktopPath(), entry); !failed.isEmpty())
            return refuse(QStringLiteral("io"), failed);
        outcome.changed << places.desktopPath();
    }
    visit(u"self-install-entry");

    // The login's way back, naming the copy (appimageentry.h).
    const login::EntryChange loginChange = login::writeAppImageEntries(places.dataHome, copyPath, running.extractAndRun);
    if (!loginChange.foreignPath.isEmpty()) {
        notOurs << loginChange.foreignPath;
        next.loginEntries = false;
    } else if (!loginChange.ok) {
        return refuse(QStringLiteral("io"), loginChange.error);
    }
    outcome.changed << loginChange.changed;
    if (!loginChange.changed.isEmpty())
        login::reloadBusServices();
    visit(u"self-install-login");

    // The command.
    if (!next.command.isEmpty()) {
        if (linkTarget(commandPath) != copyPath) {
            if (commandWasOurs)
                ::unlink(QFile::encodeName(commandPath).constData());
            if (::symlink(QFile::encodeName(copyPath).constData(), QFile::encodeName(commandPath).constData()) != 0) {
                if (errno != EEXIST)
                    return refuse(QStringLiteral("io"), QStringLiteral("cannot make the command %1: %2").arg(commandPath, systemText(errno)));
                notOurs << commandPath;
                next.command.clear();
                next.commandTarget.clear();
            } else {
                syncDirectory(places.commandDirectory());
                outcome.changed << commandPath;
            }
        }
    } else if (commandThere && !commandWasOurs && linkTarget(commandPath) != copyPath) {
        notOurs << commandPath;
    }
    visit(u"self-install-command");

    if (options.refreshCaches)
        refreshCaches(places);

    // Done: only what is Tavern's stays recorded.
    for (const QString &path : std::as_const(notOurs)) {
        for (qsizetype i = 0; i < next.files.size(); ++i)
            if (next.files.at(i).path == path)
                next.files.removeAt(i--);
    }
    next.state = QStringLiteral("installed");
    next.copy.previous.clear();
    noteIdentity(next);
    if (const QString failed = writeManifest(places, next); !failed.isEmpty())
        return refuse(QStringLiteral("io"), failed);
    visit(u"self-install-done");

    outcome.ok = true;
    outcome.leftAlone = notOurs;
    outcome.status = inspect(places, running);
    if (old && old->state == QLatin1String("installed") && old->version != running.version)
        outcome.notes << QStringLiteral("updated the installed Tavern from %1 to %2 at %3").arg(old->version, running.version, copyPath);
    else
        outcome.notes << QStringLiteral("installed Tavern %1 at %2").arg(running.version, copyPath);
    if (!self)
        outcome.notes << QStringLiteral("the applications menu starts it from now on; the file %1 can be deleted").arg(running.image);
    if (outcome.status.command)
        outcome.notes << (outcome.status.commandOnPath ? QStringLiteral("'tavern' works in a terminal (%1)").arg(commandPath)
                                                       : QStringLiteral("the command is %1; %2 is not on your PATH")
                                                             .arg(commandPath, places.commandDirectory()));
    if (!outcome.status.commandFirstOnPath.isEmpty() && outcome.status.commandFirstOnPath != commandPath)
        outcome.notes << QStringLiteral("'tavern' typed in a terminal still starts %1").arg(outcome.status.commandFirstOnPath);
    if (!outcome.status.packageEntry.isEmpty())
        outcome.notes << QStringLiteral("a package of Tavern is installed too; the applications menu now starts this copy, and "
                                        "'tavern self-uninstall' gives the menu back to the package");
    return outcome;
}

// --- uninstall ---------------------------------------------------------------

Outcome uninstall(const Places &places, const Running &running, const Options &options)
{
    Outcome outcome;
    const auto visit = [&](QStringView point) {
        if (options.killPoint)
            options.killPoint(point);
    };
    const auto refuse = [&](const QString &kind, const QString &error) {
        outcome.kind = kind;
        outcome.error = error;
        outcome.status = inspect(places, running);
        return outcome;
    };
    if (running.image.isEmpty())
        return refuse(QStringLiteral("not-appimage"), notFromAppImageSentence(running));
    std::optional<Manifest> manifest = readManifest(places);
    // The game first of all checks: while it runs or installs, nothing at
    // all is removed.
    std::unique_ptr<GameRemoval> game;
    if (options.removeGame) {
        game = std::make_unique<GameRemoval>(places);
        if (!game->blocked().isEmpty())
            return refuse(game->blockedKind(), game->blocked());
    }
    if (manifest) {
        manifest->state = QStringLiteral("removing");
        if (const QString failed = writeManifest(places, *manifest); !failed.isEmpty())
            return refuse(QStringLiteral("io"), failed);
        visit(u"self-uninstall-recorded");

        const auto removeRecorded = [&](const Recorded &file) -> bool {
            removePart(file.path);
            QString error;
            switch (removeIfOurs(file.path, file, &error)) {
            case Found::Ours:
                outcome.changed << file.path;
                break;
            case Found::Foreign:
                if (!error.isEmpty()) {
                    outcome.kind = QStringLiteral("io");
                    outcome.error = error;
                    return false;
                }
                outcome.leftAlone << file.path;
                break;
            case Found::Absent:
                break;
            }
            return true;
        };
        if (const Recorded *entry = manifest->file(places.desktopPath()))
            if (!removeRecorded(*entry))
                return refuse(outcome.kind, outcome.error);
        visit(u"self-uninstall-entry");
        for (const Recorded &file : std::as_const(manifest->files)) {
            if (file.path == places.desktopPath())
                continue;
            if (!removeRecorded(file))
                return refuse(outcome.kind, outcome.error);
            // Empty size directories go; the hicolor tree others share stays.
            QDir().rmdir(QFileInfo(file.path).absolutePath());
            QDir().rmdir(QFileInfo(QFileInfo(file.path).absolutePath()).absolutePath());
            visit(u"self-uninstall-icon");
        }

        // The login's files, only while they name the copy: a login entry
        // another AppImage of Tavern wrote later is that one's.
        const login::AppImageEntries entries = login::inspectAppImageEntries(places.dataHome, {}, false);
        if (entries.anyOurs() && canonical(entries.namedImage) == canonical(places.copyPath())) {
            const login::EntryChange removed = login::removeAppImageEntries(places.dataHome);
            if (!removed.ok)
                return refuse(QStringLiteral("io"), removed.error);
            outcome.changed << removed.changed;
            if (!removed.foreignPath.isEmpty())
                outcome.leftAlone << removed.foreignPath;
            if (!removed.changed.isEmpty())
                login::reloadBusServices();
        }
        visit(u"self-uninstall-login");

        if (!manifest->command.isEmpty()) {
            struct stat commandStat{};
            if (lstatOf(manifest->command, &commandStat)) {
                if (S_ISLNK(commandStat.st_mode) && linkTarget(manifest->command) == manifest->commandTarget) {
                    if (::unlink(QFile::encodeName(manifest->command).constData()) != 0 && errno != ENOENT)
                        return refuse(QStringLiteral("io"), QStringLiteral("cannot remove %1: %2").arg(manifest->command, systemText(errno)));
                    outcome.changed << manifest->command;
                } else {
                    outcome.leftAlone << manifest->command;
                }
            }
        }
        visit(u"self-uninstall-command");

        // The copy last of Tavern's own files. When it is the running
        // program, unlinking it is fine (the running image keeps its open
        // file); nothing is read from it afterwards.
        removePart(places.copyPath());
        {
            struct stat copyStat{};
            if (lstatOf(places.copyPath(), &copyStat)) {
                const bool ours = S_ISREG(copyStat.st_mode) && (identityHolds(*manifest) || manifest->copy.accepts(sha256OfFile(places.copyPath())));
                if (ours) {
                    if (::unlink(QFile::encodeName(places.copyPath()).constData()) != 0 && errno != ENOENT)
                        return refuse(QStringLiteral("io"), QStringLiteral("cannot remove %1: %2").arg(places.copyPath(), systemText(errno)));
                    syncDirectory(places.copyDirectory());
                    outcome.changed << places.copyPath();
                } else {
                    outcome.leftAlone << places.copyPath();
                }
            }
            if (QDir().rmdir(places.copyDirectory()))
                outcome.changed << places.copyDirectory();
        }
        visit(u"self-uninstall-copy");
    } else {
        outcome.notes << QStringLiteral("Tavern is not installed on this computer from an AppImage");
    }

    if (game) {
        QString error;
        if (!game->run(options.killPoint, &outcome.changed, &outcome.leftAlone, &outcome.notes, &error))
            return refuse(QStringLiteral("io"), error);
        game.reset();
    }

    // The mimeinfo.cache the install's update-desktop-database made goes
    // when no other entry is left beside it; otherwise it is made again.
    if (manifest) {
        const QString applications = places.dataHome + QStringLiteral("/applications");
        const bool others = !QDir(applications).entryList({QStringLiteral("*.desktop")}, QDir::Files | QDir::System | QDir::Hidden).isEmpty();
        if (manifest->createdMimeCache && !others)
            ::unlink(QFile::encodeName(applications + QStringLiteral("/mimeinfo.cache")).constData());
        else if (options.refreshCaches)
            refreshCaches(places);
    }
    if (manifest || QFileInfo::exists(places.manifestPath())) {
        if (::unlink(QFile::encodeName(places.manifestPath()).constData()) == 0)
            syncDirectory(QFileInfo(places.manifestPath()).absolutePath());
        QDir().rmdir(QFileInfo(places.manifestPath()).absolutePath());
    }
    // The directories the install made, deepest first, while empty.
    if (manifest) {
        QStringList made = manifest->createdDirectories;
        std::sort(made.begin(), made.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
        for (const QString &directory : std::as_const(made))
            QDir().rmdir(directory);
    }
    visit(u"self-uninstall-done");

    outcome.ok = true;
    outcome.status = inspect(places, running);
    if (manifest) {
        outcome.notes.prepend(QStringLiteral("removed Tavern from this computer (%1 and its entries)").arg(places.copyPath()));
        if (options.removeGame)
            outcome.notes << QStringLiteral("removed the game and Tavern's settings");
        else
            outcome.notes << QStringLiteral("the game, your login and Tavern's settings stay; a Tavern installed again finds them");
        if (!outcome.status.packageEntry.isEmpty())
            outcome.notes << QStringLiteral("the applications menu starts the Tavern your package installed again");
    }
    return outcome;
}

} // namespace tavern::selfinstall
