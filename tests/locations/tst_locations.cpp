// SPDX-License-Identifier: GPL-3.0-or-later
// The Tavern folder (src/locations), checked from outside: the
// files on disk (every file's bytes, mode and link text before and after),
// the settings file, and the tavern command's own answers. Every test runs
// under a fake HOME with its own XDG directories in a temporary directory,
// so nothing of the user's is read or written; tokens are made up.

#include "canceltoken.h"
#include "foldercheck.h"
#include "foldermove.h"
#include "gameprofile.h"
#include "installlock.h"
#include "logincallback.h"
#include "places.h"
#include "resolver.h"
#include "savedlocations.h"
#include "space.h"
#include "fixtures.h"
#include "syntheticbuild.h"
#include "testpackages.h"
#include "testserver.h"
#include "tokenfile.h"

#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <vector>
#include <csignal>
#include <map>
#include <thread>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

using namespace tavern;
using namespace tavern::locations;
using namespace tavern::test;

namespace {

constexpr char unityVersion[] = "6000.3.11f1";

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &bytes, QFile::Permissions permissions = {})
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(bytes) != bytes.size())
        return false;
    file.close();
    return permissions == QFile::Permissions() || QFile::setPermissions(path, permissions);
}

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
}

QJsonObject jsonOf(const QByteArray &bytes)
{
    return QJsonDocument::fromJson(bytes.trimmed()).object();
}

QString linkText(const QString &path)
{
    QByteArray text(4096, 0);
    const ssize_t length = ::readlink(QFile::encodeName(path).constData(), text.data(), std::size_t(text.size() - 1));
    text.truncate(length < 0 ? 0 : length);
    return QString::fromLocal8Bit(text);
}

// Every entry of a tree: its kind, permission bits, and bytes (MD5) or link
// text. Two trees are the same when their pictures are.
using Picture = std::map<QString, QString>;

Picture pictureOf(const QString &root)
{
    Picture picture;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        struct stat status{};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            continue;
        const QString relative = path.mid(root.size() + 1);
        const QString mode = QString::number(status.st_mode & 07777, 8);
        if (S_ISLNK(status.st_mode))
            picture[relative] = QStringLiteral("link %1").arg(linkText(path));
        else if (S_ISDIR(status.st_mode))
            picture[relative] = QStringLiteral("dir %1").arg(mode);
        else
            picture[relative] = QStringLiteral("file %1 %2").arg(mode, QString::fromLatin1(QCryptographicHash::hash(readFile(path), QCryptographicHash::Md5).toHex()));
    }
    return picture;
}

QString describe(const Picture &a, const Picture &b)
{
    QStringList lines;
    for (const auto &[path, what] : a)
        if (b.find(path) == b.end() || b.at(path) != what)
            lines << QStringLiteral("- %1 %2").arg(path, what);
    for (const auto &[path, what] : b)
        if (a.find(path) == a.end() || a.at(path) != what)
            lines << QStringLiteral("+ %1 %2").arg(path, what);
    return lines.join(u'\n');
}

// The room every disk has in these tests (foldercheck.h, the testing aid
// TAVERN_TEST_FREE_BYTES): plenty, whatever this machine has free. The tests
// of a full disk put in their own; one test reads the real room.
constexpr qint64 declaredRoom = 1'000'000'000'000;

// A fake user: HOME and the four XDG directories inside one temporary
// directory, set for this process (the in-process checks) and handed to
// every tavern command the test starts, with the declared room.
struct FakeUser {
    QTemporaryDir root;
    QHash<QByteArray, QByteArray> saved;

    explicit FakeUser(const QString &base = {}) : root(base.isEmpty() ? QDir::tempPath() + "/tavern-locations-XXXXXX" : base + "/tavern-locations-XXXXXX")
    {
        if (!root.isValid())
            qFatal("no temporary directory");
        for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TAVERN_CRASH_AT",
                                 "TAVERN_TEST_FREE_BYTES"})
            saved.insert(name, qgetenv(name));
        QDir().mkpath(home());
        set(home(), config(), data(), cache(), state());
    }
    ~FakeUser()
    {
        for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
            if (it.value().isNull())
                qunsetenv(it.key().constData());
            else
                qputenv(it.key().constData(), it.value());
        }
        // A test may leave a read-only folder behind.
        QDirIterator it(root.path(), QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext())
            QFile::setPermissions(it.next(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    void set(const QString &h, const QString &c, const QString &d, const QString &k, const QString &s)
    {
        qputenv("HOME", QFile::encodeName(h));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(c));
        qputenv("XDG_DATA_HOME", QFile::encodeName(d));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(k));
        qputenv("XDG_STATE_HOME", QFile::encodeName(s));
        qunsetenv("TAVERN_CRASH_AT");
        qputenv("TAVERN_TEST_FREE_BYTES", QByteArray::number(declaredRoom));
    }
    QString path(const QString &relative) const { return root.path() + QLatin1Char('/') + relative; }
    QString home() const { return path("home"); }
    QString config() const { return home() + "/.config"; }
    QString data() const { return home() + "/.local/share"; }
    QString cache() const { return home() + "/.cache"; }
    QString state() const { return home() + "/.local/state"; }
    QString settings() const { return config() + "/tavern/settings.json"; }
    QJsonObject settingsObject() const { return jsonOf(readFile(settings())); }

    QProcessEnvironment environment(const QString &crashAt = {}) const
    {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "TAVERN_TEST_FREE_BYTES"})
            environment.insert(QLatin1String(name), qEnvironmentVariable(name));
        environment.remove(QStringLiteral("TAVERN_CRASH_AT"));
        if (!crashAt.isEmpty())
            environment.insert(QStringLiteral("TAVERN_CRASH_AT"), crashAt);
        environment.remove(QStringLiteral("DISPLAY"));
        environment.remove(QStringLiteral("WAYLAND_DISPLAY"));
        environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        return environment;
    }
};

struct Run {
    int exitCode = -1;
    bool killed = false;
    QByteArray out;
    QByteArray err;
    // The result: the last line of standard output, or the error.
    QJsonObject json() const { return jsonOf(exitCode == 0 ? lastLine(out) : err); }
    static QByteArray lastLine(const QByteArray &text)
    {
        const QList<QByteArray> lines = text.trimmed().split('\n');
        return lines.isEmpty() ? QByteArray() : lines.last();
    }
};

// The tavern command, with the local server answering from this thread's
// event loop while it runs.
Run tavernRun(const FakeUser &user, const QStringList &arguments, const QString &crashAt = {}, qint64 timeoutMs = 120000,
              const QHash<QString, QString> &extra = {})
{
    QProcess process;
    QProcessEnvironment environment = user.environment(crashAt);
    for (auto it = extra.cbegin(); it != extra.cend(); ++it)
        environment.insert(it.key(), it.value());
    process.setProcessEnvironment(environment);
    process.start(QStringLiteral(TAVERN_BINARY), arguments);
    Run run;
    if (!process.waitForStarted(10000))
        return run;
    QElapsedTimer clock;
    clock.start();
    while (process.state() != QProcess::NotRunning && clock.elapsed() < timeoutMs)
        QTest::qWait(10);
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(5000);
    }
    run.out = process.readAllStandardOutput();
    run.err = process.readAllStandardError();
    run.killed = process.exitStatus() == QProcess::CrashExit;
    run.exitCode = run.killed ? -1 : process.exitCode();
    return run;
}

// A Tavern folder as one looks after an install and a login, small: the
// marker, the game with its state and the token's link, the saved login
// (made-up bytes) beside it, the side directory with a staged tree an
// install left, the game's home and the store.
void makeFolder(const QString &folder, bool sideDirectory = true)
{
    QVERIFY(QDir().mkpath(folder));
    QCOMPARE(writeMarker(folder), QString());
    QVERIFY(writeFile(folder + "/hearthstone/.tavern/install.json", R"({"version": "1.0.0.100", "buildId": 100})"));
    QVERIFY(writeFile(folder + "/hearthstone/Data/cards0.unity3d", randomBytes(300000, 1)));
    QVERIFY(writeFile(folder + "/hearthstone/Data/cards1.unity3d", randomBytes(70000, 2)));
    QVERIFY(writeFile(folder + "/hearthstone/Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", QFile::ReadOwner | QFile::ReadGroup | QFile::ReadOther));
    QVERIFY(::symlink("../.hearthstone.tavern-token", QFile::encodeName(folder + "/hearthstone/token").constData()) == 0);
    QVERIFY(writeFile(folder + "/.hearthstone.tavern-token", "MADE-UP-TOKEN-BYTES", QFile::ReadOwner | QFile::WriteOwner));
    if (sideDirectory)
        QVERIFY(writeFile(folder + "/.hearthstone.tavern/next/Data/partial.bin", randomBytes(5000, 3)));
    QVERIFY(writeFile(folder + "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt", "graphicsquality=0\n"));
    // The logs Tavern keeps and its detailed network log setting
    // (src/game/gamelogs.h): Tavern's own files inside the game's home.
    QVERIFY(writeFile(folder + "/game-home/Library/Preferences/Blizzard/Hearthstone/log.config",
                      "[GameNetLogger]\nLogLevel=1\nFilePrinting=true\nConsolePrinting=false\nScreenPrinting=false\n"));
    QVERIFY(writeFile(folder + "/game-home/.local/state/tavern/game-20261206-175117-000.log", "the game's output\n"));
    QVERIFY(writeFile(folder + "/game-home/.local/state/tavern/player-20261206-175117-000.log", "the game's log\n",
                      QFile::ReadOwner | QFile::WriteOwner));
    QVERIFY(writeFile(folder + "/store/tavern-store.json", R"({"format": 1})"));
    QVERIFY(writeFile(folder + "/store/config/ab/cd/abcd", randomBytes(900, 4)));
}

// The game files of a synthetic build the installer can make launchable,
// as tests/realbackend's.
QList<SyntheticFile> gameFiles(const QString &standIns, quint32 seed)
{
    const auto covered = coveredImport(standIns);
    if (!covered)
        qFatal("the built stand-ins export nothing");
    return {
        {"Hearthstone.app/Contents/Resources/Data/globalgamemanagers", serializedFile(unityVersion, 3000)},
        {"Hearthstone.app/Contents/Resources/Data/Managed/Assembly-CSharp.dll", managedAssembly({*covered}, 20000)},
        {"Hearthstone.app/Contents/Resources/PlayerIcon.icns", icnsWith(QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray(300, 'p'))},
        {"Data/OSX/cards0.unity3d", randomBytes(400000, seed)},
        {"Data/OSX/cards1.unity3d", randomBytes(70000, seed + 1)},
        {"Strings/enUS/GLOBAL.txt", "GLOBAL_OK\tOK\n", {"OSX", "enUS", "Production"}, true},
    };
}

QString standInsDir()
{
    static const QString dir = [] {
        const QString found = builtStandIns();
        if (found.isEmpty())
            qFatal("no built stand-ins: run bin/build (it makes <build>/stubs) or set TAVERN_STUBS_DIR");
        return found;
    }();
    return dir;
}

// Moves every entry of a listing that is not in `before`.
QStringList newEntries(const QString &directory, const QStringList &before)
{
    QStringList found;
    for (const QString &name : QDir(directory).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        if (!before.contains(name))
            found << name;
    return found;
}

QStringList everythingUnder(const QString &directory)
{
    QStringList all;
    QDirIterator it(directory, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext())
        all << it.next().mid(directory.size() + 1);
    all.sort();
    return all;
}

// What a copy must keep besides the bytes: every
// entry's permission bits, its modification time to the nanosecond (files,
// directories and links) and its POSIX ACLs, as getxattr(2) reads them.
QString xattrHex(const QString &path, const char *name)
{
    QByteArray value(4096, 0);
    const ssize_t length = ::lgetxattr(QFile::encodeName(path).constData(), name, value.data(), std::size_t(value.size()));
    return length < 0 ? QString() : QString::fromLatin1(value.left(length).toHex());
}

Picture metadataOf(const QString &root, bool withRoot = true)
{
    Picture picture;
    const auto add = [&picture](const QString &path, const QString &relative) {
        struct stat status{};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            return;
        const qint64 mtime = qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec;
        picture[relative] = QStringLiteral("%1 %2 acl=%3 default=%4")
                                .arg(QString::number(status.st_mode & 07777, 8))
                                .arg(mtime)
                                .arg(S_ISLNK(status.st_mode) ? QString() : xattrHex(path, "system.posix_acl_access"))
                                .arg(S_ISDIR(status.st_mode) ? xattrHex(path, "system.posix_acl_default") : QString());
    };
    if (withRoot)
        add(root, QStringLiteral("."));
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        add(path, path.mid(root.size() + 1));
    }
    return picture;
}

// A run of the tavern command inside a mount namespace of its own (an
// unprivileged user namespace, unshare(1)), after `setup` (shell commands,
// mounts) ran there; nothing it mounts is seen outside it.
Run tavernInNamespace(const FakeUser &user, const QString &setup, const QStringList &arguments)
{
    QProcess process;
    process.setProcessEnvironment(user.environment());
    process.start(QStringLiteral("unshare"), QStringList{"-rm", "sh", "-c", setup + "\nexec \"$0\" \"$@\"", QStringLiteral(TAVERN_BINARY)} + arguments);
    Run run;
    if (!process.waitForStarted(10000) || !process.waitForFinished(60000))
        return run;
    run.out = process.readAllStandardOutput();
    run.err = process.readAllStandardError();
    run.killed = process.exitStatus() == QProcess::CrashExit;
    run.exitCode = run.killed ? -1 : process.exitCode();
    return run;
}

bool namespacesWork()
{
    return QProcess::execute(QStringLiteral("unshare"), {"-rm", "true"}) == 0;
}

// A disk this machine does not have, for the probe and the free space.
ProbeResult noLinks(const QString &)
{
    return ProbeResult{Finding::NoHardLinks, QStringLiteral("link: Operation not permitted"), false};
}
ProbeResult noSymlinks(const QString &)
{
    return ProbeResult{Finding::NoSymlinks, QStringLiteral("symlink: Operation not permitted"), false};
}

// A disk that is not connected, simulated: the
// directory moves away (to DIR-away) and, with `mountPoint`, an empty
// directory stays under its name, as a mount point does.
void unplug(const QString &dir, bool mountPoint)
{
    QVERIFY(QFile::rename(dir, dir + "-away"));
    if (mountPoint)
        QVERIFY(QDir().mkdir(dir));
}

void plugBack(const QString &dir)
{
    if (QFileInfo::exists(dir))
        QVERIFY(QDir().rmdir(dir));
    QVERIFY(QFile::rename(dir + "-away", dir));
}

// The names in a directory as bytes (readdir(3)), for names that are not
// valid UTF-8.
QList<QByteArray> rawNames(const QString &dir)
{
    QList<QByteArray> names;
    DIR *stream = ::opendir(QFile::encodeName(dir).constData());
    if (!stream)
        return names;
    while (const dirent *entry = ::readdir(stream))
        if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0)
            names << QByteArray(entry->d_name);
    ::closedir(stream);
    std::sort(names.begin(), names.end());
    return names;
}

quint64 inodeOf(const QString &path)
{
    struct stat status{};
    return ::lstat(QFile::encodeName(path).constData(), &status) == 0 ? quint64(status.st_ino) : 0;
}

// A small shared library put before the C library (LD_PRELOAD) that logs
// every fsync(2) and rename(2), renameat(2) and renameat2(2) of the tavern
// command, with the paths behind the descriptors (/proc/self/fd), one line
// each, to $TAVERN_SYSCALL_LOG: what reaches the disk and in which order,
// seen from outside the code. Built once with the
// system's C compiler; empty when there is none.
QString syscallLogger()
{
    static const QString built = [] {
        static QTemporaryDir dir(QDir::tempPath() + "/tavern-syscalls-XXXXXX");
        const QString compiler = QStandardPaths::findExecutable(QStringLiteral("cc"));
        if (!dir.isValid() || compiler.isEmpty())
            return QString();
        const QByteArray source = R"C(
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static void pathOf(int fd, char *out, size_t size)
{
    char link[64];
    if (fd == AT_FDCWD) {
        if (!getcwd(out, size))
            out[0] = 0;
        return;
    }
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t length = readlink(link, out, size - 1);
    out[length < 0 ? 0 : length] = 0;
}
static void joined(int dir, const char *name, char *out, size_t size)
{
    char base[PATH_MAX];
    if (name[0] == '/') {
        snprintf(out, size, "%s", name);
        return;
    }
    pathOf(dir, base, sizeof base);
    snprintf(out, size, "%s/%s", base, name);
}
static void put(const char *line)
{
    const char *log = getenv("TAVERN_SYSCALL_LOG");
    if (!log)
        return;
    int fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    ssize_t ignored = write(fd, line, strlen(line));
    (void)ignored;
    close(fd);
}
int fsync(int fd)
{
    static int (*real)(int);
    char path[PATH_MAX], line[PATH_MAX + 16];
    if (!real)
        real = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
    pathOf(fd, path, sizeof path);
    int result = real(fd);
    snprintf(line, sizeof line, "fsync %s\n", path);
    put(line);
    return result;
}
static void logRename(int da, const char *a, int db, const char *b)
{
    char from[PATH_MAX], to[PATH_MAX], line[2 * PATH_MAX + 16];
    joined(da, a, from, sizeof from);
    joined(db, b, to, sizeof to);
    snprintf(line, sizeof line, "rename %s %s\n", from, to);
    put(line);
}
int rename(const char *a, const char *b)
{
    static int (*real)(const char *, const char *);
    if (!real)
        real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    int result = real(a, b);
    if (result == 0)
        logRename(AT_FDCWD, a, AT_FDCWD, b);
    return result;
}
int renameat(int da, const char *a, int db, const char *b)
{
    static int (*real)(int, const char *, int, const char *);
    if (!real)
        real = (int (*)(int, const char *, int, const char *))dlsym(RTLD_NEXT, "renameat");
    char from[PATH_MAX], to[PATH_MAX];
    joined(da, a, from, sizeof from);
    joined(db, b, to, sizeof to);
    int result = real(da, a, db, b);
    if (result == 0)
        logRename(AT_FDCWD, from, AT_FDCWD, to);
    return result;
}
int renameat2(int da, const char *a, int db, const char *b, unsigned int flags)
{
    static int (*real)(int, const char *, int, const char *, unsigned int);
    if (!real)
        real = (int (*)(int, const char *, int, const char *, unsigned int))dlsym(RTLD_NEXT, "renameat2");
    char from[PATH_MAX], to[PATH_MAX];
    joined(da, a, from, sizeof from);
    joined(db, b, to, sizeof to);
    int result = real(da, a, db, b, flags);
    if (result == 0)
        logRename(AT_FDCWD, from, AT_FDCWD, to);
    return result;
}
)C";
        QFile file(dir.path() + "/logger.c");
        if (!file.open(QIODevice::WriteOnly) || file.write(source) != source.size())
            return QString();
        file.close();
        const QString library = dir.path() + "/logger.so";
        if (QProcess::execute(compiler, {"-shared", "-fPIC", "-O1", "-o", library, file.fileName(), "-ldl"}) != 0)
            return QString();
        return library;
    }();
    return built;
}

// The tavern command with the logger above; its lines.
QStringList loggedSyscalls(const FakeUser &user, const QStringList &arguments, int *exitCode)
{
    const QString log = user.path("syscalls.log");
    QFile::remove(log);
    QString asan = qEnvironmentVariable("ASAN_OPTIONS");
    asan += QLatin1String(asan.isEmpty() ? "verify_asan_link_order=0" : ":verify_asan_link_order=0");
    const Run run = tavernRun(user, arguments, {}, 120000,
                              {{"LD_PRELOAD", syscallLogger()}, {"TAVERN_SYSCALL_LOG", log}, {"ASAN_OPTIONS", asan}});
    *exitCode = run.exitCode;
    if (run.exitCode != 0)
        qWarning().noquote() << run.err;
    return QString::fromUtf8(readFile(log)).split(u'\n', Qt::SkipEmptyParts);
}

// The index of the first line from `from` on that matches, or -1.
qsizetype lineAt(const QStringList &lines, const QRegularExpression &pattern, qsizetype from = 0)
{
    for (qsizetype i = std::max<qsizetype>(from, 0); i < lines.size(); ++i)
        if (pattern.match(lines.at(i)).hasMatch())
            return i;
    return -1;
}

} // namespace

// ---- the person's own entries in the Tavern folder ------------------------------------------

// Someone's entries beside Tavern's: a folder with a tree, a file and a
// hidden file. Their names, sorted.
QStringList addTheirs(const QString &folder)
{
    [&] {
        QVERIFY(writeFile(folder + "/bliz/notes.txt", "my notes"));
        QVERIFY(writeFile(folder + "/bliz/deep/inner.bin", randomBytes(4000, 9)));
        QVERIFY(writeFile(folder + "/photo.jpg", randomBytes(2000, 8)));
        QVERIFY(writeFile(folder + "/.hidden-config", "mine=1\n"));
    }();
    return {".hidden-config", "bliz", "photo.jpg"};
}

// Every entry under the given names of `folder`, as lstat(2) gives it:
// kind and bits, inode, modification and change time (a rename or a
// write changes the change time), and a file's bytes or a link's text.
// Nothing below a link is followed; a directory that cannot be read is
// shown by itself.
Picture stampsOf(const QString &folder, const QStringList &names)
{
    Picture picture;
    const auto add = [&picture, &folder](const QString &path) {
        struct stat status{};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0) {
            picture[path.mid(folder.size() + 1)] = QStringLiteral("missing");
            return status;
        }
        QString what = QStringLiteral("%1 ino=%2 m=%3.%4 c=%5.%6")
                           .arg(QString::number(status.st_mode, 8))
                           .arg(status.st_ino)
                           .arg(status.st_mtim.tv_sec)
                           .arg(status.st_mtim.tv_nsec)
                           .arg(status.st_ctim.tv_sec)
                           .arg(status.st_ctim.tv_nsec);
        if (S_ISREG(status.st_mode) && (status.st_mode & S_IRUSR))
            what += u' ' + QString::fromLatin1(QCryptographicHash::hash(readFile(path), QCryptographicHash::Md5).toHex());
        if (S_ISLNK(status.st_mode))
            what += u' ' + linkText(path);
        picture[path.mid(folder.size() + 1)] = what;
        return status;
    };
    for (const QString &name : names) {
        const struct stat status = add(folder + u'/' + name);
        if (!S_ISDIR(status.st_mode) || (status.st_mode & 0500) != 0500)
            continue;
        QDirIterator it(folder + u'/' + name, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext())
            add(it.next());
    }
    return picture;
}

// The tree without the given top-level names.
Picture withoutNames(Picture picture, const QStringList &names)
{
    for (auto it = picture.begin(); it != picture.end();) {
        const QString top = it->first.section(u'/', 0, 0);
        if (names.contains(top))
            it = picture.erase(it);
        else
            ++it;
    }
    return picture;
}

// The JSON lines of a command's standard output.
QList<QJsonObject> jsonLines(const QByteArray &out)
{
    QList<QJsonObject> lines;
    for (const QByteArray &line : out.trimmed().split('\n'))
        lines << jsonOf(line);
    return lines;
}


class LocationsTests : public QObject {
    Q_OBJECT

private slots:
    // ---- criterion 5: nothing chosen, nothing silently defaulted ----------------------

    void aCommandRefusesUntilAFolderIsChosen_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("install") << QStringList{"install", "--dry-run"};
        QTest::newRow("verify") << QStringList{"verify", "--no-repair"};
        QTest::newRow("status") << QStringList{"status", "--offline"};
        QTest::newRow("launch") << QStringList{"launch", "--check"};
        QTest::newRow("logout") << QStringList{"logout"};
        QTest::newRow("store") << QStringList{"store", "status"};
    }

    void aCommandRefusesUntilAFolderIsChosen()
    {
        QFETCH(QStringList, arguments);
        FakeUser user;
        const Run run = tavernRun(user, arguments + QStringList{"--json"});
        QCOMPARE(run.exitCode, 1);
        QVERIFY(run.out.isEmpty());
        const QJsonObject error = jsonOf(run.err);
        QCOMPARE(error.value("kind").toString(), QString("no-folder"));
        QVERIFY2(error.value("error").toString().contains("tavern folder --set DIR"), run.err.constData());
        QVERIFY2(error.value("error").toString().contains("--folder DIR"), run.err.constData());
        // Nothing was made anywhere.
        QCOMPARE(everythingUnder(user.home()), QStringList());
        const Run text = tavernRun(user, arguments);
        QCOMPARE(text.exitCode, 1);
        QVERIFY2(text.err.startsWith("tavern: Tavern does not know yet where to keep the game"), text.err.constData());
    }

    void everyCommandUsesTheChosenFolder()
    {
        FakeUser user;
        const QString folder = user.path("games/tavern");
        Run run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), folder);
        QVERIFY(QFileInfo(folder + "/" + markerName).isFile());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), folder);
        // The settings directory holds the settings file and nothing else.
        QCOMPARE(everythingUnder(user.config()), (QStringList{"tavern", "tavern/settings.json"}));
        QCOMPARE(QFileInfo(user.settings()).permissions() & (QFile::ReadOther | QFile::ReadGroup), QFile::Permissions());

        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        const QJsonObject places = run.json().value("places").toObject();
        QCOMPARE(places.value("gameDir").toString(), folder + "/hearthstone");
        QCOMPARE(places.value("gameHome").toString(), folder + "/game-home");
        QCOMPARE(places.value("store").toString(), folder + "/store");

        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), folder + "/hearthstone");
        // --game-dir still wins, and --folder names another folder for one run.
        run = tavernRun(user, {"status", "--offline", "--json", "--game-dir", user.path("elsewhere/hs")});
        QCOMPARE(run.json().value("gameDir").toString(), user.path("elsewhere/hs"));
        run = tavernRun(user, {"status", "--offline", "--json", "--folder", user.path("other")});
        QCOMPARE(run.json().value("gameDir").toString(), user.path("other/hearthstone"));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), folder);
        // --settings names another settings file.
        QVERIFY(writeFile(user.path("alt.json"), QJsonDocument(QJsonObject{{"tavernFolder", user.path("alt")}}).toJson()));
        run = tavernRun(user, {"status", "--offline", "--json", "--settings", user.path("alt.json")});
        QCOMPARE(run.json().value("gameDir").toString(), user.path("alt/hearthstone"));
        run = tavernRun(user, {"store", "status", "--json"});
        QVERIFY2(run.exitCode == 0 || run.err.contains((folder + "/store").toUtf8()), run.err.constData());
        // A second choice of another folder is a move, not a choice.
        run = tavernRun(user, {"folder", "--set", user.path("second"), "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("already-chosen"));
        QVERIFY(!QFileInfo::exists(user.path("second")));
    }

    // ---- criterion 3: every refusal, with its sentence -----------------------------------

    void everyRefusalHasItsKind_data()
    {
        QTest::addColumn<QString>("setup");
        QTest::addColumn<QString>("expected");
        QTest::newRow("not absolute") << "relative" << "not-absolute";
        QTest::newRow("root") << "root" << "root";
        QTest::newRow("home") << "home" << "home";
        QTest::newRow("holds home") << "contains-home" << "contains-home";
        QTest::newRow("through a link") << "link" << "through-link";
        QTest::newRow("inside the game") << "inside-game" << "inside-game";
        QTest::newRow("inside the game's home") << "inside-home" << "inside-game";
        QTest::newRow("inside the store") << "inside-store" << "inside-store";
        QTest::newRow("a file") << "file" << "not-a-directory";
        QTest::newRow("someone's files") << "foreign" << "foreign";
        QTest::newRow("read-only folder") << "read-only" << "not-writable";
        QTest::newRow("read-only parent") << "read-only-parent" << "not-writable";
        QTest::newRow("no hard links") << "no-links" << "no-hard-links";
        QTest::newRow("no symbolic links") << "no-symlinks" << "no-symlinks";
        QTest::newRow("no room for the game") << "full" << "no-room";
        QTest::newRow("no room for the download") << "nearly-full" << "little-room";
    }

    void everyRefusalHasItsKind()
    {
        QFETCH(QString, setup);
        QFETCH(QString, expected);
        FakeUser user;
        // An earlier install, whose places a new folder may not lie in.
        const Places legacy = legacyPlaces();
        QVERIFY(writeFile(legacy.gameDirectory + "/.tavern/install.json", R"({"version": "1.0.0.100"})"));
        QVERIFY(writeFile(legacy.gameHome + "/Library/x", "x"));
        QVERIFY(writeFile(legacy.store + "/tavern-store.json", "{}"));
        CheckContext context;
        context.protectedPlaces = {legacy};
        QString path;
        if (setup == "relative") {
            path = "games/tavern";
        } else if (setup == "root") {
            path = "/";
        } else if (setup == "home") {
            path = user.home();
        } else if (setup == "contains-home") {
            path = QFileInfo(user.home()).absolutePath();
        } else if (setup == "link") {
            QVERIFY(QDir().mkpath(user.path("elsewhere")));
            QVERIFY(::symlink(QFile::encodeName(user.path("elsewhere")).constData(), QFile::encodeName(user.home() + "/Games").constData()) == 0);
            path = user.home() + "/Games/Tavern";
        } else if (setup == "inside-game") {
            path = legacy.gameDirectory + "/Data";
        } else if (setup == "inside-home") {
            path = legacy.gameHome + "/folder";
        } else if (setup == "inside-store") {
            path = legacy.store + "/folder";
        } else if (setup == "file") {
            path = user.home() + "/notes";
            QVERIFY(writeFile(path, "mine"));
        } else if (setup == "foreign") {
            path = user.home() + "/Documents";
            QVERIFY(writeFile(path + "/letter.txt", "mine"));
        } else if (setup == "read-only") {
            path = user.home() + "/locked";
            QVERIFY(QDir().mkpath(path));
            QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::ExeOwner));
        } else if (setup == "read-only-parent") {
            QVERIFY(QDir().mkpath(user.home() + "/locked"));
            QVERIFY(QFile::setPermissions(user.home() + "/locked", QFile::ReadOwner | QFile::ExeOwner));
            path = user.home() + "/locked/Tavern";
        } else if (setup == "no-links") {
            path = user.home() + "/Tavern";
            context.probe = noLinks;
        } else if (setup == "no-symlinks") {
            path = user.home() + "/Tavern";
            context.probe = noSymlinks;
        } else if (setup == "full") {
            path = user.home() + "/Tavern";
            context.freeSpace = [](const QString &) { return qint64(2'000'000'000); };
        } else if (setup == "nearly-full") {
            path = user.home() + "/Tavern";
            context.freeSpace = [](const QString &) { return gameBytes + 100'000'000; };
        }
        const QStringList before = everythingUnder(user.root.path());
        const FolderCheck check = checkFolder(path, context);
        const QString found = nameOf(check.refusal != Finding::None ? check.refusal : check.warning);
        QCOMPARE(found, expected);
        // Nothing was created by the check: the probe went again.
        QCOMPARE(everythingUnder(user.root.path()), before);
        const QString sentence = sentenceOf(check.ok() ? check.warning : check.refusal, shownPath(check.asked), shownPath(check.real));
        QVERIFY(!sentence.isEmpty());
        if (setup == "link") {
            QCOMPARE(check.real, user.path("elsewhere/Tavern"));
            QVERIFY2(sentence.contains(user.path("elsewhere/Tavern")), qPrintable(sentence));
        }
        if (setup == "home")
            QVERIFY2(sentence.startsWith("~ is your home folder"), qPrintable(sentence));
        if (setup == "read-only" || setup == "read-only-parent")
            QVERIFY2(check.detail.contains("Permission denied"), qPrintable(check.detail));
        if (setup == "full") {
            QCOMPARE(check.freeBytes, qint64(2'000'000'000));
            QCOMPARE(check.neededBytes, gameBytes);
        }
        if (setup == "nearly-full") {
            QVERIFY(check.ok());
            QCOMPARE(check.downloadBytes, downloadBytes);
        }
        // The same refusal through `tavern folder --set` (the probe is the
        // real one there, so only where it does not decide; the room is
        // declared to the command as well).
        if (setup != "no-links" && setup != "no-symlinks") {
            QHash<QString, QString> room;
            if (context.freeSpace)
                room.insert(QStringLiteral("TAVERN_TEST_FREE_BYTES"), QString::number(context.freeSpace(path)));
            const Run run = tavernRun(user, {"folder", "--set", path, "--json"}, {}, 120000, room);
            QCOMPARE(run.exitCode, 1);
            QCOMPARE(jsonOf(run.err).value("kind").toString(), expected);
            QVERIFY(!QFileInfo::exists(user.settings()));
        }
    }

    void aWarningIsThePersonsToAccept()
    {
        FakeUser user;
        CheckContext context;
        context.freeSpace = [](const QString &) { return gameBytes + 100'000'000; };
        const QString folder = user.home() + "/Tavern";
        ChoiceOutcome refused = chooseFolder(user.settings(), folder, false, {}, context);
        QVERIFY(!refused.ok);
        QCOMPARE(refused.kind, QString("little-room"));
        QVERIFY(!QFileInfo::exists(folder));
        const ChoiceOutcome accepted = chooseFolder(user.settings(), folder, true, {}, context);
        QVERIFY2(accepted.ok, qPrintable(accepted.error));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), folder);
    }

    void theRealProbeLeavesNothingBehind()
    {
        FakeUser user;
        for (const QString &base : {user.home(), QStringLiteral("/dev/shm")}) {
            const QStringList before = QDir(base).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
            const ProbeResult probed = probeFileSystem(base);
            QCOMPARE(probed.refusal, Finding::None);
            // tmpfs can exchange two directories in one step.
            QVERIFY(probed.exchange);
            QCOMPARE(QDir(base).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), before);
        }
        // An empty folder and a Tavern folder are fine; a folder that is
        // not there yet too.
        CheckContext context;
        QVERIFY(QDir().mkpath(user.home() + "/empty"));
        QVERIFY(checkFolder(user.home() + "/empty", context).ok());
        QVERIFY(checkFolder(user.home() + "/not/there/yet", context).ok());
        // Only a directory with one of Tavern's names is no evidence of a
        // Tavern folder; an install's state is.
        QVERIFY(writeFile(user.home() + "/played/game-home/Library/x", "x"));
        QCOMPARE(checkFolder(user.home() + "/played", context).refusal, Finding::Foreign);
        QVERIFY(writeFile(user.home() + "/played/hearthstone/.tavern/install.json", R"({"version": "1.0.0.100"})"));
        QVERIFY(checkFolder(user.home() + "/played", context).ok());
        makeFolder(user.home() + "/kept");
        const FolderCheck kept = checkFolder(user.home() + "/kept", context);
        QVERIFY(kept.ok());
        QVERIFY(kept.tavernFolder);
        QVERIFY(kept.holdsGame);
        QCOMPARE(kept.neededBytes, qint64(0));
        QVERIFY(!QFileInfo::exists(user.home() + "/not"));
    }

    // The numbers the first run shows are the recorded build's (space.h).
    void theRoomNeededIsTheRecordedBuilds()
    {
        QVERIFY(gameBytes + downloadBytes > 13'500'000'000 && gameBytes + downloadBytes < 14'500'000'000);
        TAVERN_REQUIRE_RECORDING();
        QProcess plan;
        plan.start(QStringLiteral(TAVERN_BINARY),
                   {"plan", "--region", "eu", "--locale", "enUS", "--fixtures", tavern::test::recordedDirectory(), "--json"});
        QVERIFY(plan.waitForFinished(60000));
        QCOMPARE(plan.exitCode(), 0);
        const QJsonObject object = QJsonDocument::fromJson(plan.readAllStandardOutput()).object();
        QCOMPARE(qint64(object.value("totals").toObject().value("bytes").toDouble()), gameFilesBytes);
        QList<qint64> sizes;
        for (const QJsonValue file : object.value("files").toArray())
            sizes.append(qint64(file.toObject().value("size").toDouble()));
        std::sort(sizes.begin(), sizes.end(), std::greater<>());
        qint64 largest = 0;
        for (qsizetype i = 0; i < 8 && i < sizes.size(); ++i)
            largest += sizes.at(i);
        QCOMPARE(storeShareBytes, largest);
    }

    // The Unity player's share of it, measured on the reference copy.
    void theRoomOfThePlayerIsTheReferenceCopys()
    {
        const QString player = QStringLiteral(TAVERN_SOURCE_ROOT "/reference/unity-player/6000.3.11f1");
        if (!QFileInfo(player).isDir())
            QSKIP(qPrintable(QStringLiteral("needs the reference copy of the Unity player in %1 (not part of the repository)").arg(player)));
        QCOMPARE(treeBytes(player), playerBytes);
    }

    // ---- criterion 4: an earlier install is kept --------------------------------------------

    void anEarlierInstallIsFoundAndKept()
    {
        FakeUser user;
        const Places legacy = legacyPlaces();
        const QString folder = legacyFolder();
        makeFolder(user.path("seed"));
        // The layout before the Tavern folder: game and home in the data directory,
        // the store in the cache.
        QVERIFY(QDir().mkpath(folder));
        for (const char *name : {"hearthstone", "game-home", ".hearthstone.tavern-token"})
            QVERIFY(QFile::rename(user.path("seed/") + name, folder + "/" + name));
        QVERIFY(QDir().mkpath(QFileInfo(legacy.store).absolutePath()));
        QVERIFY(QFile::rename(user.path("seed/store"), legacy.store));
        const Picture game = pictureOf(folder);
        const Picture store = pictureOf(legacy.store);

        const FoundInstall found = findEarlierInstall();
        QVERIFY(found.game && found.home && found.store && found.token);
        QCOMPARE(found.version, QString("1.0.0.100"));
        QCOMPARE(found.folder, folder);
        Run run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 1);
        QVERIFY2(jsonOf(run.err).value("error").toString().contains("'tavern folder --set " + folder + "' keeps using it"), run.err.constData());
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("found").toObject().value("version").toString(), QString("1.0.0.100"));
        // The proposal is the visible folder, not the earlier place.
        QCOMPARE(run.json().value("proposed").toString(), user.home() + "/Games/Tavern");

        run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("keptEarlier").toBool(), true);
        // The game and the login are where they were, untouched; the store
        // came into the folder; nothing was downloaded (no server here).
        Picture after = pictureOf(folder);
        QCOMPARE(after.erase(QString(markerName)), std::size_t(1));
        for (auto it = after.begin(); it != after.end();)
            it = it->first.startsWith("store") ? after.erase(it) : std::next(it);
        QVERIFY2(after == game, qPrintable(describe(game, after)));
        QVERIFY2(pictureOf(folder + "/store") == store, qPrintable(describe(store, pictureOf(folder + "/store"))));
        QVERIFY(!QFileInfo::exists(legacy.store));
        const QJsonObject settings = user.settingsObject();
        QCOMPARE(settings.value("tavernFolder").toString(), folder);
        QVERIFY(!settings.contains("storeFrom"));
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), folder + "/hearthstone");
        // Asked once: the next look finds a chosen folder.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("chosen").toBool(), true);
        QVERIFY(!run.json().contains("found"));
    }

    // ---- the proposal of the first run ------------------------------------------------------

    void theFirstRunProposesAVisibleFolder()
    {
        FakeUser user;
        const QString games = user.home() + "/Games";
        QCOMPARE(gamesFolder(), games);
        QCOMPARE(proposedFolder(), games + "/Tavern");
        Run run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("chosen").toBool(true), false);
        QCOMPARE(run.json().value("proposed").toString(), games + "/Tavern");
        run = tavernRun(user, {"folder"});
        QVERIFY2(run.out.contains(QString("(proposed: %1/Tavern)").arg(games).toUtf8()), run.out.constData());
        // Not there yet, and neither is its parent: both are made when the
        // folder is chosen.
        QVERIFY(checkFolder(proposedFolder(), CheckContext{}).ok());
        QVERIFY(!QFileInfo::exists(games));
        run = tavernRun(user, {"folder", "--set", proposedFolder(), "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QVERIFY(QFileInfo(games + "/Tavern/" + markerName).isFile());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), games + "/Tavern");
    }

    void theProposalStepsAsideFromSomeoneElsesFolder()
    {
        FakeUser user;
        const QString games = user.home() + "/Games";
        // An empty folder and a Tavern folder are proposed as they are.
        QVERIFY(QDir().mkpath(games + "/Tavern"));
        QCOMPARE(proposedFolder(), games + "/Tavern");
        makeFolder(games + "/Tavern");
        QCOMPARE(proposedFolder(), games + "/Tavern");
        QVERIFY(QDir(games + "/Tavern").removeRecursively());
        // Someone else's folder, a file and a link take the name: the next
        // free one is proposed, and the check takes it.
        QVERIFY(writeFile(games + "/Tavern/notes.txt", "mine"));
        QCOMPARE(proposedFolder(), games + "/Tavern-2");
        QVERIFY(writeFile(games + "/Tavern-2", "a file"));
        QVERIFY(::symlink("Tavern", QFile::encodeName(games + "/Tavern-3").constData()) == 0);
        QCOMPARE(proposedFolder(), games + "/Tavern-4");
        const FolderCheck check = checkFolder(proposedFolder(), CheckContext{});
        QVERIFY2(check.ok(), qPrintable(nameOf(check.refusal)));
        const Run run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("proposed").toString(), games + "/Tavern-4");
        QCOMPARE(readFile(games + "/Tavern/notes.txt"), QByteArray("mine"));
    }

    void aLinkedGamesFolderIsProposedWhereItLeads()
    {
        FakeUser user;
        QVERIFY(QDir().mkpath(user.path("disk/Games")));
        QVERIFY(::symlink(QFile::encodeName(user.path("disk/Games")).constData(), QFile::encodeName(user.home() + "/Games").constData()) == 0);
        QCOMPARE(proposedFolder(), user.path("disk/Games/Tavern"));
        QVERIFY(checkFolder(proposedFolder(), CheckContext{}).ok());
        // The plain path would be refused for the link.
        QCOMPARE(checkFolder(user.home() + "/Games/Tavern", CheckContext{}).refusal, Finding::ThroughLink);
    }

    // The one test that asks the disk for its room: a sane number, and
    // what the check counts with when no room is declared.
    void theRealRoomIsASaneNumber()
    {
        FakeUser user;
        qunsetenv("TAVERN_TEST_FREE_BYTES");
        const qint64 free = freeBytesAt(user.home());
        QVERIFY2(free >= 0 && free < (qint64(1) << 60), qPrintable(QString::number(free)));
        const FolderCheck check = checkFolder(user.home() + "/Tavern", CheckContext{});
        // Others write to the same disk meanwhile: near, not equal.
        QVERIFY2(check.freeBytes >= 0 && check.freeBytes < (qint64(1) << 60), qPrintable(QString::number(check.freeBytes)));
        QVERIFY2(qAbs(check.freeBytes - free) < 1'000'000'000, qPrintable(QStringLiteral("%1 %2").arg(free).arg(check.freeBytes)));
        // A declared room is what the check counts with, and it decides.
        qputenv("TAVERN_TEST_FREE_BYTES", "1000");
        const FolderCheck full = checkFolder(user.home() + "/Tavern", CheckContext{});
        QCOMPARE(full.freeBytes, qint64(1000));
        QCOMPARE(full.refusal, Finding::NoRoom);
        QCOMPARE(freeBytesAt(user.home()) >= 0, true);
    }

    void keepingAStoreAcrossDisksSurvivesKills_data()
    {
        QTest::addColumn<QString>("point");
        QTest::addColumn<bool>("sameDisk");
        QTest::newRow("chosen") << "folder-chosen" << false;
        QTest::newRow("staged") << "store-staged" << false;
        QTest::newRow("copying") << "store-copying:2" << false;
        QTest::newRow("moved in") << "store-moved" << false;
        QTest::newRow("removing the earlier one") << "store-removing:2" << false;
        // One rename on one file system, then its flush.
        QTest::newRow("same disk, renamed") << "store-renamed" << true;
        QTest::newRow("same disk, flushed") << "store-moved" << true;
    }

    void keepingAStoreAcrossDisksSurvivesKills()
    {
        QFETCH(QString, point);
        QFETCH(bool, sameDisk);
        FakeUser user;
        // The cache on another file system than the data.
        QTemporaryDir cache(QStringLiteral("/dev/shm/tavern-cache-XXXXXX"));
        QVERIFY(cache.isValid());
        if (!sameDisk)
            qputenv("XDG_CACHE_HOME", QFile::encodeName(cache.path()));
        const Places legacy = legacyPlaces();
        makeFolder(user.path("seed"));
        QVERIFY(QDir().mkpath(legacyFolder()));
        QVERIFY(QFile::rename(user.path("seed/hearthstone"), legacy.gameDirectory));
        QVERIFY(QDir().mkpath(QFileInfo(legacy.store).absolutePath()));
        QVERIFY(QProcess::execute("cp", {"-a", user.path("seed/store"), legacy.store}) == 0);
        const Picture store = pictureOf(legacy.store);
        Run run = tavernRun(user, {"folder", "--set", legacyFolder(), "--json"}, point);
        QVERIFY2(run.killed, run.err.constData());
        // Any next start finishes it.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), legacyFolder());
        QVERIFY2(pictureOf(legacyFolder() + "/store") == store, qPrintable(describe(store, pictureOf(legacyFolder() + "/store"))));
        QVERIFY(!QFileInfo::exists(legacy.store));
        QVERIFY(!QFileInfo::exists(legacyFolder() + "/store.tavern-incoming"));
        QVERIFY(QDir(legacyFolder()).entryList({".store.tavern-incoming-*"}, QDir::AllEntries | QDir::Hidden).isEmpty());
        QVERIFY(!user.settingsObject().contains("storeFrom"));
        QVERIFY(!user.settingsObject().contains("storeMove"));
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
    }

    void anOldSettingsFileKeepsWorking_data()
    {
        QTest::addColumn<QString>("shape");
        QTest::addColumn<QString>("source");
        // Its places make one folder: taken as that folder.
        QTest::newRow("a folder's places") << "fits" << "folder";
        // Only the game elsewhere, home and store at the old defaults: three
        // places, kept as they are.
        QTest::newRow("only the game elsewhere") << "game-only" << "custom";
        QTest::newRow("another name") << "renamed" << "custom";
        // Other files beside an installed game stay where they are and are
        // named; the folder is still taken.
        QTest::newRow("a folder with other files") << "crowded" << "folder";
        // Other files and no sign of Tavern but the older settings' word:
        // not claimed (a first choice would refuse it as someone else's).
        QTest::newRow("a folder with other files, nothing installed") << "crowded-empty" << "custom";
    }

    void anOldSettingsFileKeepsWorking()
    {
        QFETCH(QString, shape);
        QFETCH(QString, source);
        FakeUser user;
        const QString games = user.path("games");
        QString game = games + "/hearthstone", home = games + "/game-home", store = games + "/store";
        QJsonObject locationsObject{{"gameDirectory", game}, {"gameHome", home}, {"store", store}};
        if (shape == "game-only") {
            locationsObject = QJsonObject{{"gameDirectory", game}};
            home = legacyPlaces().gameHome;
            store = legacyPlaces().store;
        } else if (shape == "renamed") {
            game = games + "/HS";
            locationsObject.insert("gameDirectory", game);
        } else if (shape.startsWith("crowded")) {
            QVERIFY(writeFile(games + "/other-game/readme", "not Tavern's"));
        }
        if (shape != "crowded-empty")
            QVERIFY(writeFile(game + "/.tavern/install.json", R"({"version": "1.0.0.100"})"));
        else
            QVERIFY(QDir().mkpath(game));
        QVERIFY(writeFile(user.settings(), QJsonDocument(QJsonObject{{"format", 1}, {"region", "us"}, {"locations", locationsObject}}).toJson()));
        const Layout layout = resolve(Overrides{});
        QCOMPARE(layout.source == Source::Folder ? QString("folder") : layout.source == Source::Custom ? QString("custom") : QString("other"), source);
        QCOMPARE(layout.places.gameDirectory, game);
        QCOMPARE(layout.places.gameHome, home);
        QCOMPARE(layout.places.store, store);
        Run run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), game);
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("source").toString(), source);
        if (source == "folder") {
            QCOMPARE(layout.folder, games);
            QVERIFY(layout.derivedFromOldShape);
            const QStringList foreign = shape == "crowded" ? QStringList{"other-game"} : QStringList{};
            QCOMPARE(layout.foreign, foreign);
            QCOMPARE(run.json().value("foreign").toVariant().toStringList(), foreign);
            if (shape == "crowded") {
                const Run said = tavernRun(user, {"folder"});
                QVERIFY2(QString::fromUtf8(said.out).contains("note: other-game is not Tavern's and stays in " + games + ". A move of the folder leaves it there too."),
                         qPrintable(said.out));
            }
            // Written as the folder once chosen (the window does this at
            // its start); the other settings stay.
            const ChoiceOutcome kept = chooseFolder(user.settings(), games, true);
            QVERIFY2(kept.ok, qPrintable(kept.error));
            QCOMPARE(kept.foreign, foreign);
            const QJsonObject settings = user.settingsObject();
            QCOMPARE(settings.value("tavernFolder").toString(), games);
            QCOMPARE(settings.value("region").toString(), QString("us"));
            QVERIFY(!settings.value("locations").toObject().contains("gameDirectory"));
            QCOMPARE(resolve(Overrides{}).places.gameDirectory, game);
        } else {
            // A move needs one folder first.
            run = tavernRun(user, {"folder", "--move", user.path("new"), "--json"});
            QCOMPARE(run.exitCode, 1);
            QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("custom-locations"));
        }
    }

    // ---- criterion 3: moving later ----------------------------------------------------------

    void aMoveTakesEverythingAlong_data()
    {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::addColumn<bool>("copies");
        QTest::addColumn<bool>("side");
        QTest::newRow("one file system") << "tmp" << "tmp" << false << true;
        // /dev/shm and /tmp are two tmpfs mounts on this machine.
        QTest::newRow("across file systems") << "shm" << "tmp" << true << true;
        QTest::newRow("into an empty folder") << "tmp" << "tmp-empty" << false << true;
        // No install left anything beside the game: nothing comes along
        // but what is there (the move's own lock leaves no side directory).
        QTest::newRow("one file system, nothing beside the game") << "tmp" << "tmp" << false << false;
        QTest::newRow("across file systems, nothing beside the game") << "shm" << "tmp" << true << false;
    }

    void aMoveTakesEverythingAlong()
    {
        QFETCH(QString, from);
        QFETCH(QString, to);
        QFETCH(bool, copies);
        QFETCH(bool, side);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = from == "shm" ? shm.path() + "/Tavern" : user.path("old/Tavern");
        const QString target = user.path("new/place/Tavern");
        if (to == "tmp-empty")
            QVERIFY(QDir().mkpath(target));
        makeFolder(source, side);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"});
        QCOMPARE(run.exitCode, 0);
        const QJsonObject result = run.json();
        QCOMPARE(result.value("copied").toBool(), copies);
        QVERIFY2(!result.contains("problem"), run.out.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        Picture after = pictureOf(target);
        // A copy's marker names the move; the side directory's lock is gone.
        if (copies)
            after[QString(markerName)] = before.at(QString(markerName));
        QVERIFY2(after == before, qPrintable(describe(before, after)));
        QVERIFY(!QFileInfo::exists(source));
        QVERIFY(!QFileInfo::exists(target + "/.hearthstone.tavern/lock"));
        QCOMPARE(QFileInfo::exists(target + "/.hearthstone.tavern"), side);
        // The login's link points at the moved login.
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("gameDir").toString(), target + "/hearthstone");
    }

    void aMoveIsRefusedWhileTheGameRuns()
    {
        FakeUser user;
        const QString source = user.path("Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        auto playing = launch::InstallLock::acquire(source + "/hearthstone", launch::LockPurpose::Play, "tavern launch");
        QVERIFY(playing.ok());
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("New");
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(!outcome.ok);
        QCOMPARE(outcome.kind, QString("game-running"));
        QVERIFY(!QFileInfo::exists(user.path("New")));
        QVERIFY(!user.settingsObject().contains("folderMove"));
        playing.value().release();
        auto installing = launch::InstallLock::acquire(source + "/hearthstone", launch::LockPurpose::Install, "tavern install");
        QVERIFY(installing.ok());
        QCOMPARE(moveFolder(request).kind, QString("install-running"));
    }

    void aMoveIsRefusedWhereItCannotGo_data()
    {
        QTest::addColumn<QString>("target");
        QTest::addColumn<QString>("kind");
        QTest::newRow("the same") << "same" << "same-as-current";
        QTest::newRow("inside") << "inside" << "inside-current";
        QTest::newRow("around") << "around" << "contains-current";
        QTest::newRow("not empty") << "full" << "not-empty";
        QTest::newRow("a Tavern folder") << "tavern" << "not-empty";
    }

    void aMoveIsRefusedWhereItCannotGo()
    {
        QFETCH(QString, target);
        QFETCH(QString, kind);
        FakeUser user;
        const QString source = user.path("games/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QString to = target == "same" ? source : target == "inside" ? source + "/sub" : target == "around" ? user.path("games") : user.path("other");
        if (target == "full")
            QVERIFY(writeFile(to + "/file", "x"));
        if (target == "tavern")
            makeFolder(to);
        const Picture before = pictureOf(source);
        const Run run = tavernRun(user, {"folder", "--move", to, "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), kind);
        QVERIFY(pictureOf(source) == before);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
    }

    void aCancelledMoveLeavesEverythingWhereItWas()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        CancelToken token;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("New");
        request.cancel = &token;
        int copiedFiles = 0;
        request.onProgress = [&](const MoveProgress &progress) {
            if (progress.stage == MoveProgress::Stage::Copying && ++copiedFiles == 3)
                token.cancel();
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(outcome.cancelled);
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(user.path("New")));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QVERIFY(!QFileInfo::exists(source + "/.hearthstone.tavern/lock"));
    }

    // A kill at every named point of the move: the next start of any
    // Tavern finds one complete folder named in the settings, nothing of the
    // other left, and the move can be made again. Across disks also with
    // either disk not connected at the next start (its mount point left
    // empty, or nothing there) and connected again one start later: while
    // it is away, the folder in use is complete or named as missing, any
    // leftover is named, nothing foreign is touched; once it is back, the
    // same holds as without.
    void aKilledMoveIsPutRightByTheNextStart_data()
    {
        QTest::addColumn<bool>("acrossDisks");
        QTest::addColumn<QString>("point");
        QTest::addColumn<QString>("away");
        QTest::addColumn<bool>("mountPoint");
        for (const char *point : {"move-recorded", "move-renamed", "move-rename-synced", "move-switched", "move-done"})
            QTest::newRow(qPrintable(QString("rename, %1").arg(point))) << false << QString(point) << QString() << false;
        for (const char *point : {"move-recorded", "move-staged", "move-copying:1", "move-copying:6", "move-copying:12", "move-compared",
                                  "move-marked", "move-placed", "move-switched", "move-removing:1", "move-removing:4", "move-done"}) {
            QTest::newRow(qPrintable(QString("copy, %1").arg(point))) << true << QString(point) << QString() << false;
            for (const char *away : {"target", "old"}) {
                QTest::newRow(qPrintable(QString("copy, %1, the %2 disk away, its mount point left").arg(point, away)))
                    << true << QString(point) << QString(away) << true;
                QTest::newRow(qPrintable(QString("copy, %1, the %2 disk away").arg(point, away))) << true << QString(point) << QString(away) << false;
            }
        }
    }

    void aKilledMoveIsPutRightByTheNextStart()
    {
        QFETCH(bool, acrossDisks);
        QFETCH(QString, point);
        QFETCH(QString, away);
        QFETCH(bool, mountPoint);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString oldDisk = acrossDisks ? shm.path() + "/old" : user.path("old");
        const QString newDisk = user.path("new");
        const QString source = oldDisk + "/Tavern";
        const QString target = newDisk + "/Tavern";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        // Someone's file beside the target: never touched.
        QVERIFY(writeFile(user.path("new/theirs.txt"), "someone else's"));
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, point);
        QVERIFY2(run.killed, qPrintable(QString("not killed at %1: %2 %3").arg(point, run.out, run.err)));
        const auto complete = [&](const QString &folder) {
            Picture after = pictureOf(folder);
            if (folder == target && acrossDisks)
                after[QString(markerName)] = before.at(QString(markerName));
            after.erase(".hearthstone.tavern/lock");
            return after == before && readFile(folder + "/hearthstone/token") == QByteArray("MADE-UP-TOKEN-BYTES");
        };
        if (!away.isEmpty()) {
            const QString disk = away == "target" ? newDisk : oldDisk;
            unplug(disk, mountPoint);
            run = tavernRun(user, {"folder", "--json"});
            QCOMPARE(run.exitCode, 0);
            const QString inUse = run.json().value("folder").toString();
            QCOMPARE(user.settingsObject().value("tavernFolder").toString(), inUse);
            QVERIFY2(inUse == source || inUse == target, qPrintable(inUse));
            const QString problem = run.json().value("problem").toString();
            // Complete, or named as not there.
            if (!(inUse.startsWith(disk + "/") && !QFileInfo::exists(inUse + "/hearthstone")))
                QVERIFY2(complete(inUse), qPrintable(point + ": " + inUse + " is not complete"));
            else
                QVERIFY2(problem.contains(inUse) || run.json().value("missing").toBool(), run.out.constData());
            // What is left to do is named.
            if (user.settingsObject().contains("folderMove"))
                QVERIFY2(problem.contains(disk), qPrintable(point + ": the record stays but the result does not say why: " + run.out));
            plugBack(disk);
            QCOMPARE(readFile(user.path("new/theirs.txt")), QByteArray("someone else's"));
        }
        // The next start, of any command.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QVERIFY2(!run.json().contains("problem"), run.out.constData());
        const QString now = run.json().value("folder").toString();
        QVERIFY2(now == source || now == target, qPrintable(now));
        const QString other = now == source ? target : source;
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), now);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        Picture after = pictureOf(now);
        if (now == target && acrossDisks)
            after[QString(markerName)] = before.at(QString(markerName));
        after.erase(".hearthstone.tavern/lock");
        QVERIFY2(after == before, qPrintable(point + ":\n" + describe(before, after)));
        QVERIFY2(!QFileInfo::exists(other), qPrintable(point + ": " + other + " is still there: " + everythingUnder(other).join(", ")));
        QVERIFY(!QFileInfo::exists(now + "/.hearthstone.tavern/lock"));
        // The login's link reads the saved login where the settings point.
        QCOMPARE(readFile(now + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        // Nothing of the move's own is left: no staging directory beside the
        // target, no manifest beside the settings; the foreign file stays.
        QCOMPARE(readFile(user.path("new/theirs.txt")), QByteArray("someone else's"));
        QStringList beside = QDir(user.path("new")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        beside.removeAll("Tavern");
        QCOMPARE(beside, QStringList{"theirs.txt"});
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
        // And it moves (again, or back) without trouble.
        run = tavernRun(user, {"folder", "--move", other, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), other);
    }

    // ---- what the move may delete -------------------------------------------------------------

    // The settings name the copy, a kill left the old folder, and the
    // copy is gone (its disk not connected, or something else under its
    // name) when Tavern starts again: the old folder and the journal stay.
    void aSwitchedCopyKeepsTheOldFolderWhileTheNewOneIsMissing_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("the new folder is gone") << "gone";
        QTest::newRow("another folder took its name") << "replaced";
    }

    void aSwitchedCopyKeepsTheOldFolderWhileTheNewOneIsMissing()
    {
        QFETCH(QString, how);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-switched");
        QVERIFY2(run.killed, run.err.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY(QFile::rename(target, user.path("new/unplugged")));
        if (how == "replaced")
            QVERIFY(writeFile(target + "/theirs.txt", "not the copy"));
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QVERIFY2(!run.json().value("problem").toString().isEmpty(), run.out.constData());
        QVERIFY2(pictureOf(source) == before, qPrintable(describe(before, pictureOf(source))));
        QVERIFY(user.settingsObject().contains("folderMove"));
        if (how == "replaced")
            QCOMPARE(readFile(target + "/theirs.txt"), QByteArray("not the copy"));
        // Once the copy is back, the next start finishes the move.
        if (how == "replaced")
            QVERIFY(QDir(target).removeRecursively());
        QVERIFY(QFile::rename(user.path("new/unplugged"), target));
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QVERIFY(!QFileInfo::exists(source));
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
    }

    // A cancelled copy into an empty folder that was there before
    // removes only what it made; a file another program put there stays.
    void aCancelledCopyLeavesWhatOthersPutIntoTheTarget()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("New");
        makeFolder(source);
        QVERIFY(QDir().mkpath(target));
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        CancelToken token;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = target;
        request.cancel = &token;
        int copiedFiles = 0;
        request.onProgress = [&](const MoveProgress &progress) {
            if (progress.stage == MoveProgress::Stage::Copying && ++copiedFiles == 3) {
                QVERIFY(writeFile(target + "/theirs.txt", "someone else's"));
                token.cancel();
            }
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(outcome.cancelled);
        QVERIFY(pictureOf(source) == before);
        QCOMPARE(readFile(target + "/theirs.txt"), QByteArray("someone else's"));
        QCOMPARE(QDir(user.root.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), (QStringList{"home", "New"}));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
    }

    // A kill in the middle of the copy, and a directory of someone
    // else's under the target's name before the next start: it stays.
    void aRecoveryLeavesADirectoryThatTookTheTargetsName()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-copying:6");
        QVERIFY2(run.killed, run.err.constData());
        if (QFileInfo::exists(target))
            QVERIFY(QDir(target).removeRecursively());
        QVERIFY(writeFile(target + "/theirs.txt", "someone else's"));
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), source);
        QVERIFY(pictureOf(source) == before);
        QCOMPARE(readFile(target + "/theirs.txt"), QByteArray("someone else's"));
        // Nothing of the move's own is left beside it either.
        QCOMPARE(QDir(user.path("new")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{"Tavern"});
        QVERIFY(!user.settingsObject().contains("folderMove"));
    }

    // What changes in the old folder after the copy was checked (a
    // save, a line appended to a log, a new file) is not deleted with it.
    void aChangeAfterTheCheckStaysInTheOldFolder_data()
    {
        QTest::addColumn<bool>("killed");
        QTest::newRow("in the same run") << false;
        QTest::newRow("after a kill, by the next start") << true;
    }

    void aChangeAfterTheCheckStaysInTheOldFolder()
    {
        QFETCH(bool, killed);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const QString options = "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt";
        const auto change = [&] {
            QFile log(source + options);
            QVERIFY(log.open(QIODevice::Append));
            log.write("vsync=0\n");
            log.close();
            QVERIFY(writeFile(source + "/game-home/new-save.txt", "saved after the copy"));
        };
        QString problem;
        if (killed) {
            Run run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-switched");
            QVERIFY2(run.killed, run.err.constData());
            change();
            run = tavernRun(user, {"folder", "--json"});
            QCOMPARE(run.exitCode, 0);
            problem = run.json().value("problem").toString();
        } else {
            MoveRequest request;
            request.settingsPath = user.settings();
            request.to = target;
            request.checkpoint = [&](QStringView point) {
                if (point == u"move-switched")
                    change();
            };
            const MoveOutcome outcome = moveFolder(request);
            QVERIFY2(outcome.ok, qPrintable(outcome.error));
            problem = outcome.error;
        }
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QCOMPARE(readFile(source + options), QByteArray("graphicsquality=0\nvsync=0\n"));
        QCOMPARE(readFile(source + "/game-home/new-save.txt"), QByteArray("saved after the copy"));
        QCOMPARE(readFile(target + options), QByteArray("graphicsquality=0\n"));
        // Only those two are left, and the result names them.
        QStringList left = everythingUnder(source);
        QCOMPARE(left, (QStringList{"game-home", "game-home/Library", "game-home/Library/Preferences", "game-home/Library/Preferences/Blizzard",
                                    "game-home/Library/Preferences/Blizzard/Hearthstone",
                                    "game-home/Library/Preferences/Blizzard/Hearthstone/options.txt", "game-home/new-save.txt"}));
        QVERIFY2(problem.contains("options.txt") && problem.contains("new-save.txt"), qPrintable(problem));
    }

    // A side directory that is a link to another place: the move does
    // not go through it, and the place it points at keeps its files.
    void aLinkedSideDirectoryIsNotFollowed()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        makeFolder(source, false);
        QVERIFY(writeFile(user.path("victim/keep.txt"), "not Tavern's"));
        QVERIFY(writeFile(user.path("victim/sub/also.txt"), "not Tavern's either"));
        QVERIFY(::symlink(QFile::encodeName(user.path("victim")).constData(), QFile::encodeName(source + "/.hearthstone.tavern").constData()) == 0);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture victim = pictureOf(user.path("victim"));
        const Picture before = pictureOf(source);
        const Run run = tavernRun(user, {"folder", "--move", user.path("new/Tavern"), "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("unsafe-side"));
        QVERIFY2(pictureOf(user.path("victim")) == victim, qPrintable(describe(victim, pictureOf(user.path("victim")))));
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(user.path("new/Tavern")));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
    }

    // Bringing an earlier store in neither empties a directory that was
    // already under the incoming name nor removes the earlier store when the
    // folder has a store of its own.
    void bringingAStoreInLeavesWhatIsNotItsOwn_data()
    {
        QTest::addColumn<QString>("what");
        QTest::newRow("an incoming directory was there") << "incoming";
        QTest::newRow("the folder has a store already") << "store";
    }

    void bringingAStoreInLeavesWhatIsNotItsOwn()
    {
        QFETCH(QString, what);
        FakeUser user;
        QTemporaryDir cache(QStringLiteral("/dev/shm/tavern-cache-XXXXXX"));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(cache.path()));
        const Places legacy = legacyPlaces();
        makeFolder(user.path("seed"));
        QVERIFY(QDir().mkpath(legacyFolder()));
        QVERIFY(QFile::rename(user.path("seed/hearthstone"), legacy.gameDirectory));
        QVERIFY(QDir().mkpath(QFileInfo(legacy.store).absolutePath()));
        QVERIFY(QProcess::execute("cp", {"-a", user.path("seed/store"), legacy.store}) == 0);
        const Picture store = pictureOf(legacy.store);
        if (what == "incoming")
            QVERIFY(writeFile(legacyFolder() + "/store.tavern-incoming/precious.txt", "someone's"));
        else
            QVERIFY(writeFile(legacyFolder() + "/store/tavern-store.json", R"({"format": 1, "other": true})"));
        const Picture own = pictureOf(legacyFolder() + (what == "incoming" ? "/store.tavern-incoming" : "/store"));
        const Run run = tavernRun(user, {"folder", "--set", legacyFolder(), "--json"});
        QCOMPARE(run.exitCode, 0);
        if (what == "incoming") {
            QCOMPARE(pictureOf(legacyFolder() + "/store.tavern-incoming"), own);
            QVERIFY2(pictureOf(legacyFolder() + "/store") == store, qPrintable(describe(store, pictureOf(legacyFolder() + "/store"))));
        } else {
            QCOMPARE(pictureOf(legacyFolder() + "/store"), own);
            QVERIFY2(pictureOf(legacy.store) == store, qPrintable(describe(store, pictureOf(legacy.store))));
            QVERIFY2(run.json().value("problem").toString().contains(legacy.store), run.out.constData());
        }
        QVERIFY(!user.settingsObject().contains("storeFrom"));
    }

    // A folder holding only directories with Tavern's ordinary names
    // is no evidence of a Tavern folder.
    void aFolderWithOnlyOrdinaryNamesIsNotAdopted_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow("hearthstone") << "hearthstone";
        QTest::newRow("game-home") << "game-home";
        QTest::newRow("store") << "store";
    }

    void aFolderWithOnlyOrdinaryNamesIsNotAdopted()
    {
        QFETCH(QString, name);
        FakeUser user;
        const QString folder = user.path("Projects");
        QVERIFY(writeFile(folder + "/" + name + "/notes.txt", "mine"));
        const Run run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("foreign"));
        QVERIFY(!QFileInfo::exists(user.settings()));
        QVERIFY(!QFileInfo::exists(folder + "/" + markerName));
    }

    // The chosen folder's place taken by another directory, or the
    // folder holding someone's files: a move takes neither along.
    void aMoveTakesOnlyTheChosenTavernFolder_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<bool>("acrossDisks");
        QTest::addColumn<QString>("kind");
        QTest::newRow("replaced, one file system") << "replaced" << false << "not-tavern-folder";
        QTest::newRow("replaced, across file systems") << "replaced" << true << "not-tavern-folder";
        QTest::newRow("replaced by another Tavern folder") << "other-tavern" << false << "not-tavern-folder";
    }

    void aMoveTakesOnlyTheChosenTavernFolder()
    {
        QFETCH(QString, what);
        QFETCH(bool, acrossDisks);
        QFETCH(QString, kind);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = acrossDisks ? shm.path() + "/Tavern" : user.path("old/Tavern");
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        if (what == "replaced") {
            QVERIFY(QFile::rename(source, source + ".kept"));
            QVERIFY(writeFile(source + "/hearthstone/readme.txt", "mine"));
            QVERIFY(writeFile(source + "/photos/a.jpg", "mine"));
        } else {
            QVERIFY(QFile::rename(source, source + ".kept"));
            makeFolder(source);
        }
        const Picture before = pictureOf(source);
        const Run run = tavernRun(user, {"folder", "--move", target, "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), kind);
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(target));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
    }

    // A copy keeps every entry's permission bits, times and ACLs, the
    // root's 0700 too; a file the move made is never readable to others.
    void aCopyKeepsAccessAndTimes()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(QFile::setPermissions(source, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        // An ACL for another user (nobody, 65534): not possible without
        // setfacl, on a file system without ACLs, or in a user namespace
        // that has no such user mapped.
        if (QProcess::execute("setfacl", {"-m", "u:65534:r", source + "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt"}) != 0)
            QSKIP("an ACL for user 65534 cannot be set here (no setfacl, no ACLs on /dev/shm, or no such user in this namespace)");
        QVERIFY(QProcess::execute("setfacl", {"-d", "-m", "u:65534:rx", source + "/game-home/Library"}) == 0);
        // Chosen first: the check's probe changes the folder's own time.
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const auto setTime = [](const QString &path, qint64 seconds, long nanoseconds) {
            const struct timespec times[2] = {{seconds, nanoseconds}, {seconds, nanoseconds}};
            QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, AT_SYMLINK_NOFOLLOW) == 0);
        };
        setTime(source + "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt", 1600000000, 123456789);
        setTime(source + "/hearthstone/token", 1600000100, 5);
        for (const char *directory : {"/game-home/Library/Preferences/Blizzard/Hearthstone", "/game-home/Library/Preferences/Blizzard",
                                      "/game-home/Library/Preferences", "/game-home/Library", "/game-home", "/hearthstone/Data", ""})
            setTime(source + directory, 1600000200, 42);
        const Picture before = metadataOf(source);
        // A default ACL where the copy is made gives the copy nothing of its
        // own: its access is the source's.
        QVERIFY(QDir().mkpath(user.path("new")));
        if (QProcess::execute("setfacl", {"-d", "-m", "u:65534:rwx", user.path("new")}) != 0)
            QSKIP("the file system of the test folder keeps no POSIX ACLs (setfacl failed)");
        const Run run = tavernRun(user, {"folder", "--move", target, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("copied").toBool(), true);
        QVERIFY2(!run.json().contains("problem"), run.out.constData());
        Picture after = metadataOf(target);
        // The marker names the move (and so is newer); the root's time
        // changed with it only if the marker is the last entry written.
        after.erase(QString(markerName));
        Picture expected = before;
        expected.erase(QString(markerName));
        QVERIFY2(after == expected, qPrintable(describe(expected, after)));
    }

    // After a copy to another file system the installer's fast check
    // (size and time) still holds for every file: verify hashes nothing.
    void aCopiedGameNeedsNoHashing()
    {
        FakeUser user;
        TestServer server;
        QVERIFY(server.listen());
        const SyntheticBuild build = makeBuild(gameFiles(standInsDir(), 7), QStringLiteral("1.0.0.100"), 100);
        serveBuild(server, build);
        QList<CpioItem> items = playerItems("G");
        for (CpioItem &item : items)
            if (item.name == "./Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config")
                item.data = "<?xml version=\"1.0\"?>\n<configuration>\n</configuration>\n";
        const QByteArray package = playerPackage(items);
        const QByteArray packagePath =
            "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-" + QByteArray(unityVersion) + ".pkg";
        server.route("/unity/editor/release/v1/releases?version=" + QByteArray(unityVersion),
                     Script{200, apiAnswer(QLatin1String(unityVersion), server.base().toString() + QString::fromLatin1(packagePath), package.size(),
                                           QCryptographicHash::hash(package, QCryptographicHash::Md5))});
        server.route(packagePath, Script{200, package});
        const QStringList network{"--patch-url", server.base().toString(), "--cdn-url", server.base().toString(), "--unity-api",
                                  server.base().toString(), "--stand-ins", standInsDir()};
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        Run run = tavernRun(user, {"folder", "--set", source, "--json"});
        QCOMPARE(run.exitCode, 0);
        run = tavernRun(user, QStringList{"install", "--json"} + network);
        QVERIFY2(run.exitCode == 0, run.err.constData());
        run = tavernRun(user, {"verify", "--no-repair", "--json", "--stand-ins", standInsDir()});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(run.json().value("hashed").toInt(-1), 0);
        run = tavernRun(user, {"folder", "--move", target, "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(run.json().value("copied").toBool(), true);
        run = tavernRun(user, {"verify", "--no-repair", "--json", "--stand-ins", standInsDir()});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        const QJsonObject report = run.json();
        QVERIFY2(report.value("checked").toInt() > 0, run.out.constData());
        QCOMPARE(report.value("hashed").toInt(-1), 0);
        QCOMPARE(report.value("gameDir").toString(), target + "/hearthstone");
    }

    // The switch's settings write fails, or is in place but its flush
    // is uncertain: the old folder is never removed on the strength of a
    // switch that may not last, and the next start finishes or undoes it.
    void aSwitchThatMayNotLastKeepsTheOldFolder_data()
    {
        QTest::addColumn<bool>("written");
        QTest::newRow("written, the flush uncertain") << true;
        QTest::newRow("not written") << false;
    }

    void aSwitchThatMayNotLastKeepsTheOldFolder()
    {
        QFETCH(bool, written);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        const QString settingsDir = QFileInfo(user.settings()).absolutePath();
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = target;
        request.checkpoint = [&](QStringView point) {
            if (point != u"move-placed")
                return;
            if (written)
                testing::failDirectorySyncs = 2;
            else
                QVERIFY(QFile::setPermissions(settingsDir, QFile::ReadOwner | QFile::ExeOwner));
        };
        const MoveOutcome outcome = moveFolder(request);
        testing::failDirectorySyncs = 0;
        QVERIFY(QFile::setPermissions(settingsDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY2(pictureOf(source) == before, qPrintable(describe(before, pictureOf(source))));
        QVERIFY(user.settingsObject().contains("folderMove"));
        if (written) {
            QVERIFY2(outcome.ok, qPrintable(outcome.error));
            QVERIFY2(outcome.error.contains("may not be on the disk"), qPrintable(outcome.error));
            QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        } else {
            QVERIFY(!outcome.ok);
            QCOMPARE(outcome.kind, QString("settings"));
            QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
            QVERIFY(!QFileInfo::exists(target));
        }
        // The next start.
        const Layout layout = resolve(Overrides{});
        QVERIFY2(layout.problem.isEmpty(), qPrintable(layout.problem));
        QVERIFY(!user.settingsObject().contains("folderMove"));
        const QString now = written ? target : source;
        QCOMPARE(layout.folder, now);
        Picture after = pictureOf(now);
        if (written)
            after[QString(markerName)] = before.at(QString(markerName));
        after.erase(".hearthstone.tavern/lock");
        QVERIFY2(after == before, qPrintable(describe(before, after)));
        QVERIFY(!QFileInfo::exists(written ? source : target));
    }

    // A stop asked from another thread reaches the copy between the
    // chunks of one large file, not only between files.
    void aStopReachesTheMiddleOfALargeFile()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        makeFolder(source);
        {
            QFile big(source + "/game-home/big.bin");
            QVERIFY(big.open(QIODevice::WriteOnly));
            QVERIFY(big.resize(qint64(768) << 20));
        }
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        std::atomic<bool> stop{false};
        std::atomic<qint64> copied{0};
        std::thread asker([&] {
            while (copied.load() < (qint64(8) << 20))
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            stop.store(true);
        });
        qint64 most = 0;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("New");
        request.stop = &stop;
        request.onProgress = [&](const MoveProgress &progress) {
            if (progress.stage == MoveProgress::Stage::Copying) {
                most = std::max(most, progress.bytesDone);
                copied.store(progress.bytesDone);
            }
        };
        const MoveOutcome outcome = moveFolder(request);
        copied.store(qint64(1) << 40);
        asker.join();
        QVERIFY(outcome.cancelled);
        qInfo() << "stopped after" << most << "of" << (qint64(768) << 20) << "bytes";
        QVERIFY2(most < (qint64(256) << 20), qPrintable(QString::number(most)));
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(user.path("New")));
        QCOMPARE(QDir(user.root.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{"home"});
    }

    // The old folder's login lock is held until the old folder is
    // gone, so a login that waits for it never writes into it.
    void theOldFoldersLoginLockIsHeldUntilItIsGone()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("new/Tavern");
        int tried = 0, taken = 0;
        request.checkpoint = [&](QStringView point) {
            if (point != u"move-switched" && point != u"move-removing")
                return;
            const int fd = ::open(QFile::encodeName(source).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (fd < 0)
                return;
            ++tried;
            if (::flock(fd, LOCK_EX | LOCK_NB) == 0)
                ++taken;
            ::close(fd);
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        QVERIFY(tried > 1);
        QCOMPARE(taken, 0);
    }

    // A settings file inside the folder to be moved is refused at
    // once, before any lock (it would wait for its own), and nothing moves.
    void aSettingsFileInsideTheFolderIsRefused_data()
    {
        QTest::addColumn<QString>("where");
        QTest::addColumn<bool>("acrossDisks");
        QTest::newRow("in the folder") << "settings.json" << false;
        QTest::newRow("in the folder, across file systems") << "settings.json" << true;
        QTest::newRow("deeper in the folder") << "game-home/conf/settings.json" << false;
    }

    void aSettingsFileInsideTheFolderIsRefused()
    {
        QFETCH(QString, where);
        QFETCH(bool, acrossDisks);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = acrossDisks ? shm.path() + "/Tavern" : user.path("old/Tavern");
        makeFolder(source);
        const QString settings = source + "/" + where;
        QVERIFY(chooseFolder(settings, source, true).ok);
        const Picture before = pictureOf(source);
        const Run run = tavernRun(user, {"folder", "--settings", settings, "--move", user.path("new/Tavern"), "--json"}, {}, 20000);
        QVERIFY2(!run.killed, "the move waited for its own lock");
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("settings-inside"));
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(user.path("new")));
    }

    // An old settings file whose places make one folder, and
    // another folder chosen: the earlier install stays the one in use, and
    // nothing claims it was kept elsewhere.
    void choosingAnotherFolderOverAnOldShapeKeepsTheEarlierOne()
    {
        FakeUser user;
        const QString earlier = user.path("earlier");
        QVERIFY(writeFile(earlier + "/hearthstone/.tavern/install.json", R"({"version": "1.0.0.100"})"));
        QVERIFY(writeFile(earlier + "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt", "graphicsquality=0\n"));
        QVERIFY(writeFile(earlier + "/store/tavern-store.json", R"({"format": 1})"));
        const QJsonObject places{{"gameDirectory", earlier + "/hearthstone"}, {"gameHome", earlier + "/game-home"}, {"store", earlier + "/store"}};
        QVERIFY(writeFile(user.settings(), QJsonDocument(QJsonObject{{"locations", places}}).toJson()));
        const Run run = tavernRun(user, {"folder", "--set", user.path("elsewhere"), "--allow-little-room", "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("already-chosen"));
        QVERIFY2(jsonOf(run.err).value("error").toString().contains(earlier), run.err.constData());
        QVERIFY(!QFileInfo::exists(user.path("elsewhere")));
        const Layout layout = resolve(Overrides{});
        QCOMPARE(layout.folder, earlier);
        QCOMPARE(layout.places.gameHome, earlier + "/game-home");
    }

    // Two first runs at once: the second to write finds the first's
    // choice under the settings lock and does not replace it.
    void twoFirstRunsDoNotBothChoose()
    {
        FakeUser user;
        const QString first = user.path("First"), second = user.path("Second");
        bool innerRan = false;
        ChoiceOutcome inner;
        const ChoiceOutcome outer = chooseFolder(user.settings(), first, true, [&](QStringView point) {
            if (point != u"folder-checked" || innerRan)
                return;
            innerRan = true;
            inner = chooseFolder(user.settings(), second, true);
        });
        QVERIFY(innerRan);
        QVERIFY2(inner.ok, qPrintable(inner.error));
        QVERIFY(!outer.ok);
        QCOMPARE(outer.kind, QString("already-chosen"));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), second);
    }

    // A file system mounted inside the folder is not copied as game
    // data, and a target reached through a bind mount of the folder is seen
    // as inside it. Each in a mount namespace of its own.
    void aMountInsideTheFolderIsRefused()
    {
        if (!namespacesWork())
            QSKIP("no unprivileged mount namespaces here (unshare -rm)");
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        makeFolder(source);
        QVERIFY(QDir().mkpath(source + "/game-home/backup"));
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        const QString mount = QStringLiteral("mount -t tmpfs tmpfs '%1/game-home/backup' && echo kept > '%1/game-home/backup/old-save'").arg(source);
        Run run = tavernInNamespace(user, mount, {"folder", "--move", user.path("new/Tavern"), "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("mount-inside"));
        QVERIFY(pictureOf(source) == before);
        QVERIFY(!QFileInfo::exists(user.path("new/Tavern")));
        QVERIFY(!user.settingsObject().contains("folderMove"));
        // The folder seen again at another path through a bind mount.
        QVERIFY(QDir().mkpath(user.path("alias")));
        const QString bind = QStringLiteral("mount --bind '%1' '%2'").arg(source, user.path("alias"));
        run = tavernInNamespace(user, bind, {"folder", "--move", user.path("alias/game-home/Tavern"), "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("inside-current"));
        QVERIFY(pictureOf(source) == before);
    }

    // ---- a disk that is not connected -----------------------------------------------------

    // A copy stopped before the switch, and the disk it was going to is
    // not connected at the next start (an empty mount point left, or not
    // even that): the record and the manifest stay, every start says what
    // waits and where, the folder in use keeps working, another move is
    // refused, and once the disk is back the next start cleans up by itself.
    void aStoppedCopyWaitsForItsDisk_data()
    {
        QTest::addColumn<QString>("point");
        QTest::addColumn<bool>("mountPoint");
        for (const char *point : {"move-staged", "move-copying:5", "move-marked", "move-placed"}) {
            QTest::newRow(qPrintable(QString("%1, an empty mount point").arg(point))) << QString(point) << true;
            QTest::newRow(qPrintable(QString("%1, nothing there").arg(point))) << QString(point) << false;
        }
    }

    void aStoppedCopyWaitsForItsDisk()
    {
        QFETCH(QString, point);
        QFETCH(bool, mountPoint);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString disk = user.path("disk");
        const QString target = disk + "/Tavern";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QVERIFY(writeFile(disk + "/theirs.txt", "someone else's"));
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, point);
        QVERIFY2(run.killed, qPrintable(run.out + run.err));
        unplug(disk, mountPoint);
        for (int start = 0; start < 2; ++start) {
            run = tavernRun(user, {"folder", "--json"});
            QCOMPARE(run.exitCode, 0);
            QCOMPARE(run.json().value("folder").toString(), source);
            const QString problem = run.json().value("problem").toString();
            QVERIFY2(problem.contains(disk) && problem.contains("--forget-move"), run.out.constData());
            QCOMPARE(run.json().value("pendingMove").toObject().value("to").toString(), target);
            QVERIFY(user.settingsObject().contains("folderMove"));
        }
        // The folder in use works; the command says what waits.
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), source + "/hearthstone");
        QVERIFY2(run.err.contains(disk.toUtf8()), run.err.constData());
        run = tavernRun(user, {"status", "--offline"});
        QCOMPARE(run.exitCode, 0);
        QVERIFY2(run.err.contains(disk.toUtf8()), run.err.constData());
        // Another move waits for this one.
        run = tavernRun(user, {"folder", "--move", user.path("elsewhere/Tavern"), "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("unfinished-move"));
        QVERIFY2(jsonOf(run.err).value("error").toString().contains(disk), run.err.constData());
        QVERIFY(!QFileInfo::exists(user.path("elsewhere")));
        QVERIFY2(pictureOf(source) == before, qPrintable(describe(before, pictureOf(source))));
        // The disk is back: the next start finishes the job.
        plugBack(disk);
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), source);
        QVERIFY2(!run.json().contains("problem"), run.out.constData());
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QCOMPARE(QDir(disk).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{"theirs.txt"});
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
        QVERIFY2(pictureOf(source) == before, qPrintable(describe(before, pictureOf(source))));
        QCOMPARE(readFile(source + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        run = tavernRun(user, {"folder", "--move", target, "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
    }

    // The running move: a roll-back that cannot remove its staging
    // directory keeps the record, says so, and the next start that can
    // finishes it.
    void aRollBackThatCannotCleanUpKeepsTheRecord()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString disk = user.path("disk");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QVERIFY(writeFile(disk + "/theirs.txt", "someone else's"));
        const Picture before = pictureOf(source);
        CancelToken token;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = disk + "/Tavern";
        request.cancel = &token;
        int copiedFiles = 0;
        request.onProgress = [&](const MoveProgress &progress) {
            if (progress.stage == MoveProgress::Stage::Copying && ++copiedFiles == 3) {
                QVERIFY(QFile::setPermissions(disk, QFile::ReadOwner | QFile::ExeOwner));
                token.cancel();
            }
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(QFile::setPermissions(disk, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(!outcome.ok);
        QVERIFY2(outcome.error.contains(disk), qPrintable(outcome.error));
        QVERIFY(user.settingsObject().contains("folderMove"));
        QVERIFY(pictureOf(source) == before);
        const Layout layout = resolve(Overrides{});
        QVERIFY2(layout.problem.isEmpty(), qPrintable(layout.problem));
        QCOMPARE(layout.folder, source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QCOMPARE(QDir(disk).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{"theirs.txt"});
    }

    // The switch is made, the old folder's disk is not connected while
    // its removal is due: the record stays, every start says that the old
    // folder (with a copy of the saved login) is still to be removed, and
    // once its disk is back the next start removes it.
    void aSwitchedCopyWaitsForTheOldDisk_data()
    {
        QTest::addColumn<QString>("point");
        QTest::addColumn<bool>("mountPoint");
        for (const char *point : {"move-switched", "move-removing:3"}) {
            QTest::newRow(qPrintable(QString("%1, an empty mount point").arg(point))) << QString(point) << true;
            QTest::newRow(qPrintable(QString("%1, nothing there").arg(point))) << QString(point) << false;
        }
    }

    void aSwitchedCopyWaitsForTheOldDisk()
    {
        QFETCH(QString, point);
        QFETCH(bool, mountPoint);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString oldDisk = shm.path() + "/old";
        const QString source = oldDisk + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, point);
        QVERIFY2(run.killed, qPrintable(run.out + run.err));
        unplug(oldDisk, mountPoint);
        for (int start = 0; start < 2; ++start) {
            run = tavernRun(user, {"folder", "--json"});
            QCOMPARE(run.exitCode, 0);
            QCOMPARE(run.json().value("folder").toString(), target);
            const QString problem = run.json().value("problem").toString();
            QVERIFY2(problem.contains(source) && problem.contains("saved login") && problem.contains("--forget-move"), run.out.constData());
            QVERIFY(user.settingsObject().contains("folderMove"));
        }
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), target + "/hearthstone");
        QVERIFY2(run.err.contains(source.toUtf8()), run.err.constData());
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        plugBack(oldDisk);
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QVERIFY2(!run.json().contains("problem"), run.out.constData());
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QVERIFY2(!QFileInfo::exists(source), qPrintable(everythingUnder(source).join(", ")));
        Picture after = pictureOf(target);
        after[QString(markerName)] = before.at(QString(markerName));
        after.erase(".hearthstone.tavern/lock");
        QVERIFY2(after == before, qPrintable(describe(before, after)));
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
    }

    // Something removed a file from the new folder between the kill and
    // the next start: the old folder is kept whole, and the start says so.
    void aSwitchedRecoveryKeepsTheOldFolderWhenTheNewOneLacksAFile()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-switched");
        QVERIFY2(run.killed, run.err.constData());
        QVERIFY(QFile::remove(target + "/hearthstone/Data/cards0.unity3d"));
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), target);
        QVERIFY2(run.json().value("problem").toString().contains("hearthstone/Data/cards0.unity3d"), run.out.constData());
        QVERIFY2(pictureOf(source) == before, qPrintable(describe(before, pictureOf(source))));
        QVERIFY(user.settingsObject().contains("folderMove"));
    }

    // A copy placed but not switched to is used before the next start
    // (a file edited to the same length): the roll-back leaves the edited
    // file and names it, and removes the rest of what it made.
    void aRolledBackCopyKeepsWhatChangedInIt()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        const QString options = "/game-home/Library/Preferences/Blizzard/Hearthstone/options.txt";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-placed");
        QVERIFY2(run.killed, run.err.constData());
        QCOMPARE(readFile(target + options), QByteArray("graphicsquality=0\n"));
        QVERIFY(writeFile(target + options, "graphicsquality=1\n"));
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), source);
        QVERIFY2(run.json().value("problem").toString().contains(options.mid(1)), run.out.constData());
        QCOMPARE(readFile(target + options), QByteArray("graphicsquality=1\n"));
        QVERIFY(!QFileInfo::exists(target + "/hearthstone/Data/cards0.unity3d"));
        QVERIFY(!QFileInfo::exists(target + "/.hearthstone.tavern-token"));
        QVERIFY(pictureOf(source) == before);
    }

    // A file whose name is not valid UTF-8 moves across disks as the
    // bytes it is, also when the next start finishes the move.
    void aNameThatIsNotUtf8MovesAsItIs_data()
    {
        QTest::addColumn<bool>("killed");
        QTest::newRow("in one run") << false;
        QTest::newRow("finished by the next start") << true;
    }

    void aNameThatIsNotUtf8MovesAsItIs()
    {
        QFETCH(bool, killed);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        const QByteArray odd("bad-\xff\xfe-name");
        {
            const int fd = ::open((QFile::encodeName(source + "/game-home/") + odd).constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            QVERIFY(fd >= 0);
            QCOMPARE(::write(fd, "odd bytes", 9), ssize_t(9));
            ::close(fd);
        }
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, killed ? "move-removing:2" : QString());
        if (killed) {
            QVERIFY2(run.killed, run.err.constData());
            run = tavernRun(user, {"folder", "--json"});
        }
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY2(rawNames(target + "/game-home").contains(odd), rawNames(target + "/game-home").join(", ").constData());
        const QByteArray copied = target.toUtf8() + "/game-home/" + odd;
        const int fd = ::open(copied.constData(), O_RDONLY | O_CLOEXEC);
        QVERIFY(fd >= 0);
        char bytes[32] = {};
        QCOMPARE(::read(fd, bytes, sizeof bytes), ssize_t(9));
        ::close(fd);
        QCOMPARE(QByteArray(bytes), QByteArray("odd bytes"));
        QVERIFY2(!QFileInfo::exists(source), qPrintable(everythingUnder(source).join(", ")));
        QVERIFY(!user.settingsObject().contains("folderMove"));
    }

    // A copy rolled back over an empty folder that was there before
    // leaves that very folder: the same inode, permissions, ACL and time.
    void aRolledBackCopyLeavesTheEmptyFolderThatWasThere_data()
    {
        QTest::addColumn<bool>("killed");
        QTest::newRow("killed when placed, put right by the next start") << true;
        QTest::newRow("the switch not written") << false;
    }

    void aRolledBackCopyLeavesTheEmptyFolderThatWasThere()
    {
        QFETCH(bool, killed);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString target = user.path("new/Tavern");
        const QString settingsDir = QFileInfo(user.settings()).absolutePath();
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QVERIFY(QDir().mkpath(target));
        QVERIFY(QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup));
        const bool acl = QProcess::execute("setfacl", {"-m", "u:65534:rx", target}) == 0;
        const struct timespec times[2] = {{1600000000, 7}, {1600000000, 7}};
        QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(target).constData(), times, 0) == 0);
        const quint64 inode = inodeOf(target);
        const Picture before = metadataOf(target);
        if (killed) {
            const Run run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-placed");
            QVERIFY2(run.killed, run.err.constData());
            QVERIFY(inodeOf(target) != inode);
            QCOMPARE(resolve(Overrides{}).folder, source);
        } else {
            MoveRequest request;
            request.settingsPath = user.settings();
            request.to = target;
            request.checkpoint = [&](QStringView point) {
                if (point == u"move-placed")
                    QVERIFY(QFile::setPermissions(settingsDir, QFile::ReadOwner | QFile::ExeOwner));
            };
            const MoveOutcome outcome = moveFolder(request);
            QVERIFY(QFile::setPermissions(settingsDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
            QVERIFY(!outcome.ok);
            QCOMPARE(resolve(Overrides{}).folder, source);
        }
        QCOMPARE(inodeOf(target), inode);
        const Picture after = metadataOf(target);
        QVERIFY2(after == before, qPrintable(describe(before, after)));
        if (acl)
            QVERIFY(!after.at(".").endsWith("acl= default="));
        QCOMPARE(QDir(user.path("new")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{"Tavern"});
        QVERIFY(!user.settingsObject().contains("folderMove"));
    }

    // On one file system, the rename reaches the disk (both parents
    // flushed) before the switch is written, and the switch (the settings'
    // directory flushed) before the record goes; seen in the system calls.
    void aRenameIsOnTheDiskBeforeTheSwitch()
    {
        if (syscallLogger().isEmpty())
            QSKIP("no C compiler for the system-call logger");
        FakeUser user;
        const QString source = user.path("old/Tavern");
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QVERIFY(QDir().mkpath(user.path("new")));
        int status = -1;
        const QStringList lines = loggedSyscalls(user, {"folder", "--move", target, "--json"}, &status);
        QCOMPARE(status, 0);
        const QString settings = QRegularExpression::escape(user.settings());
        const qsizetype renamed = lineAt(lines, QRegularExpression("^rename " + QRegularExpression::escape(source + " " + target) + "$"));
        QVERIFY2(renamed >= 0, qPrintable(lines.join('\n')));
        const QRegularExpression settingsWrite("^rename \\S+\\.tavern-part " + settings + "$");
        const qsizetype switched = lineAt(lines, settingsWrite, renamed);
        const qsizetype finished = lineAt(lines, settingsWrite, switched + 1);
        QVERIFY2(switched > renamed && finished > switched, qPrintable(lines.join('\n')));
        for (const QString &parent : {user.path("old"), user.path("new")}) {
            const qsizetype flushed = lineAt(lines, QRegularExpression("^fsync " + QRegularExpression::escape(parent) + "$"), renamed);
            QVERIFY2(flushed > renamed && flushed < switched, qPrintable(parent + " not flushed between the rename and the switch:\n" + lines.join('\n')));
        }
        const qsizetype settingsFlushed =
            lineAt(lines, QRegularExpression("^fsync " + QRegularExpression::escape(QFileInfo(user.settings()).absolutePath()) + "$"), switched);
        QVERIFY2(settingsFlushed > switched && settingsFlushed < finished, qPrintable(lines.join('\n')));
    }

    // A rename whose flush is not certain keeps the record, and the next
    // start finishes the move.
    void aRenameThatMayNotLastKeepsTheRecord()
    {
        FakeUser user;
        const QString source = user.path("old/Tavern");
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = target;
        request.checkpoint = [](QStringView point) {
            if (point == u"move-renamed")
                testing::failDirectorySyncs = 1000;
        };
        static_cast<void>(moveFolder(request));
        testing::failDirectorySyncs = 0;
        QVERIFY(user.settingsObject().contains("folderMove"));
        const Layout layout = resolve(Overrides{});
        QVERIFY2(layout.problem.isEmpty(), qPrintable(layout.problem));
        QCOMPARE(layout.folder, target);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        Picture after = pictureOf(target);
        after.erase(".hearthstone.tavern/lock");
        QVERIFY2(after == before, qPrintable(describe(before, after)));
    }

    // The record says the rename was switched to, but the folder is at
    // its old place (a power cut took the rename back): the settings go
    // back to where the folder is.
    void aRenameTheDiskLostIsSwitchedBack()
    {
        FakeUser user;
        const QString source = user.path("old/Tavern");
        const QString target = user.path("new/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        struct stat status{};
        QVERIFY(::stat(QFile::encodeName(source).constData(), &status) == 0);
        MoveRecord record;
        record.id = "0123456789abcdef";
        record.from = source;
        record.to = target;
        record.method = MoveRecord::Method::Rename;
        record.createdTarget = true;
        record.fromDevice = quint64(status.st_dev);
        record.fromInode = quint64(status.st_ino);
        QCOMPARE(editSettingsLocked(user.settings(),
                                    [&](QJsonObject &object) {
                                        object.insert("folderMove", record.toJson());
                                        object.insert("tavernFolder", target);
                                    }),
                 QString());
        const Run run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("folder").toString(), source);
        QVERIFY2(!run.json().contains("problem"), run.out.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
    }

    // An earlier store renamed into the folder reaches the disk (both
    // parents flushed) before the record of it is cleared.
    void aStoreRenamedInIsOnTheDiskBeforeItsRecordGoes()
    {
        if (syscallLogger().isEmpty())
            QSKIP("no C compiler for the system-call logger");
        FakeUser user;
        const Places legacy = legacyPlaces();
        const QString folder = legacyFolder();
        makeFolder(user.path("seed"));
        QVERIFY(QDir().mkpath(folder));
        for (const char *name : {"hearthstone", "game-home", ".hearthstone.tavern-token"})
            QVERIFY(QFile::rename(user.path("seed/") + name, folder + "/" + name));
        QVERIFY(QDir().mkpath(QFileInfo(legacy.store).absolutePath()));
        QVERIFY(QFile::rename(user.path("seed/store"), legacy.store));
        int status = -1;
        const QStringList lines = loggedSyscalls(user, {"folder", "--set", folder, "--json"}, &status);
        QCOMPARE(status, 0);
        const qsizetype renamed =
            lineAt(lines, QRegularExpression("^rename " + QRegularExpression::escape(legacy.store + " " + folder + "/store") + "$"));
        QVERIFY2(renamed >= 0, qPrintable(lines.join('\n')));
        const qsizetype cleared =
            lineAt(lines, QRegularExpression("^rename \\S+\\.tavern-part " + QRegularExpression::escape(user.settings()) + "$"), renamed);
        QVERIFY2(cleared > renamed, qPrintable(lines.join('\n')));
        for (const QString &parent : {folder, QFileInfo(legacy.store).absolutePath()}) {
            const qsizetype flushed = lineAt(lines, QRegularExpression("^fsync " + QRegularExpression::escape(parent) + "$"), renamed);
            QVERIFY2(flushed > renamed && flushed < cleared, qPrintable(parent + " not flushed before the record went:\n" + lines.join('\n')));
        }
        QVERIFY(!user.settingsObject().contains("storeFrom"));
    }

    // The folder the settings name is not there (a power cut, a disk
    // mounted under another name): `folder` says so, the folder found at
    // another place is taken back by its id, and no other folder is taken
    // in its place unasked.
    void aMissingFolderIsFoundAgainByItsId()
    {
        FakeUser user;
        const QString source = user.path("games/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const QString id = user.settingsObject().value("tavernFolderId").toString();
        QVERIFY(!id.isEmpty());
        const QString named = user.path("games/Moved/Tavern");
        QCOMPARE(editSettingsLocked(user.settings(), [&](QJsonObject &object) { object.insert("tavernFolder", named); }), QString());
        Run run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("missing").toBool(), true);
        QVERIFY2(run.json().value("problem").toString().contains("--set"), run.out.constData());
        run = tavernRun(user, {"status", "--offline", "--json"});
        QVERIFY2(run.err.contains(named.toUtf8()) && run.err.contains("--set"), run.err.constData());
        QVERIFY(!QFileInfo::exists(named));
        // Neither an empty folder nor another Tavern folder takes its place.
        QVERIFY(QDir().mkpath(user.path("games/Empty")));
        makeFolder(user.path("games/Other"));
        for (const QString &other : {user.path("games/Empty"), user.path("games/Other")}) {
            run = tavernRun(user, {"folder", "--set", other, "--json"});
            QCOMPARE(run.exitCode, 1);
            QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("not-the-missing-folder"));
            QVERIFY2(jsonOf(run.err).value("error").toString().contains("--replace"), run.err.constData());
            QCOMPARE(user.settingsObject().value("tavernFolder").toString(), named);
        }
        // The folder itself, found at another place.
        run = tavernRun(user, {"folder", "--set", source, "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(run.json().value("folder").toString(), source);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QCOMPARE(user.settingsObject().value("tavernFolderId").toString(), id);
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("gameDir").toString(), source + "/hearthstone");
        QVERIFY2(!run.err.contains("note"), run.err.constData());
        QCOMPARE(readFile(source + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        run = tavernRun(user, {"folder", "--json"});
        QVERIFY(!run.json().contains("missing") || !run.json().value("missing").toBool());
    }

    // A missing folder may be replaced, when asked for with --replace;
    // a folder that is there may not; another folder under the same name
    // is not the one that was chosen.
    void aMissingFolderIsReplacedOnlyWhenAsked()
    {
        FakeUser user;
        const QString source = user.path("games/Tavern");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const QString id = user.settingsObject().value("tavernFolderId").toString();
        // Present: --replace is refused.
        Run run = tavernRun(user, {"folder", "--set", user.path("games/New"), "--replace", "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("already-chosen"));
        // Another Tavern folder under its name.
        QVERIFY(QFile::rename(source, user.path("games/Tavern.away")));
        makeFolder(source);
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("missing").toBool(), true);
        run = tavernRun(user, {"folder", "--set", source, "--json"});
        QCOMPARE(run.exitCode, 1);
        QCOMPARE(jsonOf(run.err).value("kind").toString(), QString("not-the-missing-folder"));
        QCOMPARE(user.settingsObject().value("tavernFolderId").toString(), id);
        // Asked for: a new folder, with an id of its own.
        run = tavernRun(user, {"folder", "--set", user.path("games/New"), "--replace", "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), user.path("games/New"));
        QVERIFY(user.settingsObject().value("tavernFolderId").toString() != id);
        QVERIFY(!tavernRun(user, {"folder", "--json"}).json().value("missing").toBool());
    }

    // The way out of a move that waits for a disk that will not come back:
    // --forget-move says what stays where (a copy of the saved login among
    // it), drops the record, and touches nothing on the disk.
    void aPendingMoveCanBeForgotten()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        const QString source = shm.path() + "/Tavern";
        const QString disk = user.path("disk");
        const QString target = disk + "/Tavern";
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        Run run = tavernRun(user, {"folder", "--forget-move", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("forgotten").toBool(), false);
        run = tavernRun(user, {"folder", "--move", target, "--json"}, "move-placed");
        QVERIFY2(run.killed, run.err.constData());
        unplug(disk, true);
        run = tavernRun(user, {"folder", "--forget-move", "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(run.json().value("forgotten").toBool(), true);
        const QString left = run.json().value("leftBehind").toString();
        QVERIFY2(left.contains(target) && left.contains("saved login"), run.out.constData());
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
        plugBack(disk);
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.json().value("folder").toString(), source);
        QVERIFY(!run.json().contains("problem"));
        // What was left is left: Tavern no longer touches it.
        QCOMPARE(readFile(target + "/.hearthstone.tavern-token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        run = tavernRun(user, {"folder", "--move", user.path("elsewhere/Tavern"), "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
    }

    // ---- criterion 6: nothing outside the chosen folder ---------------------------------------

    void nothingLandsOutsideTheChosenFolder()
    {
        FakeUser user;
        TestServer server;
        QVERIFY(server.listen());
        const SyntheticBuild first = makeBuild(gameFiles(standInsDir(), 3), QStringLiteral("1.0.0.100"), 100);
        QList<SyntheticFile> changed = gameFiles(standInsDir(), 3);
        changed[4].content = randomBytes(90000, 40);
        changed.append({"Data/OSX/new.unity3d", randomBytes(60000, 41)});
        const SyntheticBuild second = makeBuild(changed, QStringLiteral("1.0.1.101"), 101, &first);
        serveBuild(server, first);
        QList<CpioItem> items = playerItems("G");
        for (CpioItem &item : items)
            if (item.name == "./Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config")
                item.data = "<?xml version=\"1.0\"?>\n<configuration>\n</configuration>\n";
        const QByteArray package = playerPackage(items);
        const QByteArray packagePath =
            "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-" + QByteArray(unityVersion) + ".pkg";
        server.route("/unity/editor/release/v1/releases?version=" + QByteArray(unityVersion),
                     Script{200, apiAnswer(QLatin1String(unityVersion), server.base().toString() + QString::fromLatin1(packagePath), package.size(),
                                           QCryptographicHash::hash(package, QCryptographicHash::Md5))});
        server.route(packagePath, Script{200, package});
        const QStringList network{"--patch-url", server.base().toString(), "--cdn-url", server.base().toString(), "--unity-api",
                                  server.base().toString(), "--stand-ins", standInsDir()};

        const QString parent = user.path("disk");
        QVERIFY(QDir().mkpath(parent));
        QVERIFY(writeFile(parent + "/already-here.txt", "the person's own"));
        const QStringList parentBefore = QDir(parent).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        const QString folder = parent + "/Tavern";

        // First run, headless.
        Run run = tavernRun(user, {"folder", "--set", folder, "--json"});
        QCOMPARE(run.exitCode, 0);
        // Install with no place named.
        run = tavernRun(user, QStringList{"install", "--json"} + network);
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(Run::lastLine(run.out).contains(("\"gameDir\":\"" + folder + "/hearthstone\"").toUtf8()), true);
        // A login with a made-up token, as the window's login saves it.
        auto userName = game::currentGameUser();
        auto token = game::tokenFromCallback("blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-FOLDER-TOKEN");
        QVERIFY(userName && token);
        auto profile = game::makeGameProfile(folder + "/hearthstone", folder + "/game-home", userName.value());
        QVERIFY(profile);
        QVERIFY(game::writeTokenFile(profile.value(), token.value()).ok());
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("tokenPresent").toBool(), true);
        // An update.
        serveBuild(server, second);
        run = tavernRun(user, QStringList{"install", "--json"} + network);
        QVERIFY2(run.exitCode == 0, run.err.constData());
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("version").toString(), QString("1.0.1.101"));
        QCOMPARE(run.json().value("tokenPresent").toBool(), true);
        run = tavernRun(user, {"verify", "--json", "--no-repair", "--stand-ins", standInsDir()});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        run = tavernRun(user, {"launch", "--check", "--json"});
        QVERIFY2(run.out.contains((folder + "/hearthstone").toUtf8()) || run.err.contains((folder + "/hearthstone").toUtf8()),
                 run.out + run.err);
        // A logout.
        run = tavernRun(user, {"logout", "--json"});
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(run.json().value("removed").toBool(), true);

        // Beside the folder: nothing new.
        QCOMPARE(newEntries(parent, parentBefore), QStringList{"Tavern"});
        // In the folder: only Tavern's own names; the side directory and its
        // lock are gone after the last command, the login after the logout.
        const QStringList top = QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QString &name : top)
            QVERIFY2(QStringList({".tavern-folder", "hearthstone", "game-home", "store"}).contains(name), qPrintable(name));
        QVERIFY(top.contains("hearthstone") && top.contains("store") && top.contains(".tavern-folder"));
        // Under the fake home: the settings file, and nothing else of
        // Tavern's in the data, cache or state directory.
        QCOMPARE(everythingUnder(user.config()), (QStringList{"tavern", "tavern/settings.json"}));
        QCOMPARE(everythingUnder(user.data()), QStringList());
        QCOMPARE(everythingUnder(user.cache()), QStringList());
        QCOMPARE(everythingUnder(user.state()), QStringList());
        qInfo().noquote() << "the folder holds:" << everythingUnder(folder).filter(QRegularExpression("^[^/]+(/[^/]+)?$")).join(", ");
        qInfo().noquote() << "the fake home holds:" << everythingUnder(user.home()).join(", ");
    }

    // ---- a folder that also holds the person's own entries ----------------------------------

    // Only Tavern's own entries move; the person's stay where they are,
    // unchanged to the change time, and are named before and after. The old
    // folder stays, without the marker, so it no longer looks like a
    // Tavern folder. The move back into it is refused as not empty, and
    // the refusal suggests a new folder inside it, which then works.
    void aMoveLeavesWhatIsNotTavernsWhereItIs_data()
    {
        QTest::addColumn<bool>("acrossDisks");
        QTest::addColumn<bool>("intoEmpty");
        QTest::addColumn<bool>("side");
        QTest::addColumn<bool>("json");
        QTest::newRow("one file system") << false << false << true << true;
        QTest::newRow("one file system, said in words") << false << false << true << false;
        QTest::newRow("one file system, into an empty folder") << false << true << true << true;
        QTest::newRow("one file system, nothing beside the game") << false << false << false << true;
        QTest::newRow("across file systems") << true << false << true << true;
        QTest::newRow("across file systems, into an empty folder") << true << true << true << true;
        QTest::newRow("across file systems, said in words") << true << false << false << false;
    }

    void aMoveLeavesWhatIsNotTavernsWhereItIs()
    {
        QFETCH(bool, acrossDisks);
        QFETCH(bool, intoEmpty);
        QFETCH(bool, side);
        QFETCH(bool, json);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = acrossDisks ? shm.path() + "/games" : user.path("games");
        const QString target = user.path("gamez");
        makeFolder(source, side);
        const QStringList theirs = addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        if (intoEmpty)
            QVERIFY(QDir().mkpath(target));
        const quint64 emptyInode = intoEmpty ? inodeOf(target) : 0;
        const Picture own = withoutNames(pictureOf(source), theirs);
        const Picture stamps = stampsOf(source, theirs);
        QStringList arguments{"folder", "--move", target};
        if (json)
            arguments << "--json";
        Run run = tavernRun(user, arguments);
        QVERIFY2(run.exitCode == 0, run.err.constData());
        if (json) {
            const QList<QJsonObject> lines = jsonLines(run.out);
            // Said before the first step: what stays, by name.
            const auto said = std::find_if(lines.begin(), lines.end(), [](const QJsonObject &line) { return line.value("event") == "kept"; });
            QVERIFY2(said != lines.end(), run.out.constData());
            QCOMPARE(said->value("kept").toArray().toVariantList(), QVariant(theirs).toList());
            QCOMPARE(said->value("message").toString(), QString(".hidden-config, bliz and photo.jpg are not Tavern's and stay in %1.").arg(source));
            QVERIFY(said < lines.end() - 1);
            const QJsonObject result = lines.last();
            QCOMPARE(result.value("copied").toBool(), acrossDisks);
            QCOMPARE(result.value("kept").toArray().toVariantList(), QVariant(theirs).toList());
            QVERIFY2(!result.contains("problem"), run.out.constData());
        } else {
            const QString out = QString::fromUtf8(run.out);
            const QString before = QString(".hidden-config, bliz and photo.jpg are not Tavern's and stay in %1.").arg(source);
            const QString after = QString(".hidden-config, bliz and photo.jpg are not Tavern's and stayed in %1.").arg(source);
            QVERIFY2(out.contains(before) && out.contains(after), qPrintable(out));
            QVERIFY(out.indexOf(before) < out.indexOf(QString("moved %1").arg(source)));
        }
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        // Tavern's own entries, all of them, at the new place.
        Picture after = pictureOf(target);
        if (acrossDisks)
            after[QString(markerName)] = own.at(QString(markerName));
        QVERIFY2(after == own, qPrintable(describe(own, after)));
        QVERIFY(!QFileInfo::exists(target + "/.hearthstone.tavern/lock"));
        QCOMPARE(QFileInfo::exists(target + "/.hearthstone.tavern"), side);
        if (intoEmpty && !acrossDisks)
            QVERIFY(inodeOf(target) != emptyInode);
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        // The person's entries, untouched, and nothing else in the old folder.
        QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), theirs);
        const Picture stampsAfter = stampsOf(source, theirs);
        QVERIFY2(stampsAfter == stamps, qPrintable(describe(stamps, stampsAfter)));
        QVERIFY(!lookInto(source).evidence());
        // Nothing of the move's own beside the new place or the settings.
        QCOMPARE(QDir(user.root.path()).entryList({".gamez*"}, QDir::AllEntries | QDir::Hidden), QStringList());
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
        run = tavernRun(user, {"status", "--offline", "--json"});
        QCOMPARE(run.json().value("gameDir").toString(), target + "/hearthstone");

        // Back into the old folder: it holds the person's entries, so a new
        // folder inside it is suggested, with the command that uses it.
        run = tavernRun(user, {"folder", "--move", source, "--json"});
        QCOMPARE(run.exitCode, 1);
        const QJsonObject refused = jsonOf(run.err);
        QCOMPARE(refused.value("kind").toString(), QString("not-empty"));
        QCOMPARE(refused.value("suggestion").toString(), source + "/Tavern");
        QVERIFY2(refused.value("error").toString().endsWith(QString("%1/Tavern. To use it: tavern folder --move %1/Tavern").arg(source)),
                 qPrintable(refused.value("error").toString()));
        run = tavernRun(user, {"folder", "--move", source + "/Tavern", "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source + "/Tavern");
        QVERIFY(!run.json().contains("kept"));
        QVERIFY(!QFileInfo::exists(target));
        QVERIFY2(stampsOf(source, theirs) == stamps, qPrintable(describe(stamps, stampsOf(source, theirs))));
    }

    // A move on one file system that leaves the person's entries makes a new
    // folder for Tavern's: it gets the old folder's access lists (its own
    // and the default its new entries inherit) and user attributes, not the
    // default ACL of the place it is made in. Skipped where the file system
    // keeps no POSIX ACLs.
    void aMoveWithTheirEntriesKeepsTheFoldersAccessLists()
    {
        FakeUser user;
        const QString source = user.path("games");
        const QString target = user.path("new/gamez");
        makeFolder(source);
        const QStringList theirs = addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        if (QProcess::execute("setfacl", {"-m", "u:65534:rx", source}) != 0
            || QProcess::execute("setfacl", {"-d", "-m", "u:65534:rx", source}) != 0)
            QSKIP("the file system of the test folder keeps no POSIX ACLs (setfacl failed)");
        const QByteArray note("kept with the folder");
        const bool userAttributes =
            ::setxattr(QFile::encodeName(source).constData(), "user.tavern-test", note.constData(), std::size_t(note.size()), 0) == 0;
        if (!userAttributes)
            qInfo() << "no user extended attributes here; only the ACLs are compared";
        // The place the new folder is made in hands down an ACL of its own.
        QVERIFY(QDir().mkpath(user.path("new")));
        QVERIFY(QProcess::execute("setfacl", {"-d", "-m", "u:65533:rwx", user.path("new")}) == 0);
        const QString access = xattrHex(source, "system.posix_acl_access");
        const QString inherited = xattrHex(source, "system.posix_acl_default");
        QVERIFY(!access.isEmpty() && !inherited.isEmpty());
        struct stat before{};
        QCOMPARE(::stat(QFile::encodeName(source).constData(), &before), 0);
        const Run run = tavernRun(user, {"folder", "--move", target, "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QVERIFY(!run.json().value("copied").toBool());
        QCOMPARE(run.json().value("kept").toArray().toVariantList(), QVariant(theirs).toList());
        QCOMPARE(xattrHex(target, "system.posix_acl_access"), access);
        QCOMPARE(xattrHex(target, "system.posix_acl_default"), inherited);
        if (userAttributes)
            QCOMPARE(xattrHex(target, "user.tavern-test"), QString::fromLatin1(note.toHex()));
        struct stat after{};
        QCOMPARE(::stat(QFile::encodeName(target).constData(), &after), 0);
        QCOMPARE(after.st_mode & 07777, before.st_mode & 07777);
        // The old folder keeps its own, with the person's entries.
        QCOMPARE(xattrHex(source, "system.posix_acl_access"), access);
        QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), theirs);
    }

    // The new folder is made with this user's group; giving it the old
    // folder's group fails for a group this user is not in. The move goes
    // on and its result says so, in the note the command and the window
    // show (here the failure is the tests' stand-in for that EPERM).
    void aMoveSaysWhenTheFolderCannotKeepItsGroup()
    {
        FakeUser user;
        const QString source = user.path("games");
        const QString target = user.path("new/gamez");
        makeFolder(source);
        addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        // A group of this user's besides its own that a folder may be given
        // (in a user namespace the others show as the overflow group, which
        // cannot be).
        std::vector<gid_t> groups(64);
        const int count = ::getgroups(int(groups.size()), groups.data());
        gid_t other = gid_t(-1);
        for (int i = 0; i < count && other == gid_t(-1); ++i) {
            const gid_t group = groups[std::size_t(i)];
            if (group != ::getegid() && ::chown(QFile::encodeName(source).constData(), uid_t(-1), group) == 0)
                other = group;
        }
        if (other == gid_t(-1))
            QSKIP("the test user is in no other group a folder may be given, so the old folder cannot have another group");
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = target;
        testing::failGroupChange = true;
        const MoveOutcome outcome = moveFolder(request);
        testing::failGroupChange = false;
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        QVERIFY2(outcome.error.startsWith(target + " has the group "), qPrintable(outcome.error));
        QVERIFY2(outcome.error.contains(QString::fromLocal8Bit(std::strerror(EPERM))), qPrintable(outcome.error));
        struct stat moved{};
        QCOMPARE(::stat(QFile::encodeName(target).constData(), &moved), 0);
        QVERIFY(moved.st_gid != other);
        // Where the group can be given, it is, and nothing is said.
        QCOMPARE(::chown(QFile::encodeName(target).constData(), uid_t(-1), other), 0);
        request.to = user.path("again/gamez");
        const MoveOutcome again = moveFolder(request);
        QVERIFY2(again.ok, qPrintable(again.error));
        QVERIFY2(!again.error.contains(" has the group "), qPrintable(again.error));
        QCOMPARE(::stat(QFile::encodeName(request.to).constData(), &moved), 0);
        QCOMPARE(moved.st_gid, other);
    }

    // Settings of the shape before the folder existed, whose places make a
    // folder that also holds the person's entries: the folder is taken, the
    // entries are named, and a move takes only Tavern's own entries along.
    void aMoveFromAnOldShapeFolderLeavesTheirEntries()
    {
        FakeUser user;
        const QString source = user.path("games");
        const QString target = user.path("gamez");
        makeFolder(source);
        QVERIFY(QFile::remove(source + "/" + QString(markerName)));
        const QStringList theirs = addTheirs(source);
        const QJsonObject places{{"gameDirectory", source + "/hearthstone"}, {"gameHome", source + "/game-home"}, {"store", source + "/store"}};
        QVERIFY(writeFile(user.settings(), QJsonDocument(QJsonObject{{"format", 1}, {"region", "eu"}, {"locations", places}}).toJson()));
        const Layout layout = resolve(Overrides{});
        QVERIFY(layout.source == Source::Folder);
        QVERIFY(layout.derivedFromOldShape);
        QCOMPARE(layout.folder, source);
        QCOMPARE(layout.foreign, theirs);
        Run run = tavernRun(user, {"folder"});
        QVERIFY2(QString::fromUtf8(run.out).contains(
                     QString("note: .hidden-config, bliz and photo.jpg are not Tavern's and stay in %1. A move of the folder leaves them there too.")
                         .arg(source)),
                 run.out.constData());
        const Picture own = withoutNames(pictureOf(source), theirs);
        const Picture stamps = stampsOf(source, theirs);
        run = tavernRun(user, {"folder", "--move", target, "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(run.json().value("kept").toArray().toVariantList(), QVariant(theirs).toList());
        const QJsonObject settings = user.settingsObject();
        QCOMPARE(settings.value("tavernFolder").toString(), target);
        QCOMPARE(settings.value("region").toString(), QString("eu"));
        QVERIFY(!settings.value("locations").toObject().contains("gameDirectory"));
        // Tavern's own entries at the new place (with the marker the
        // adoption wrote), the person's untouched in the old one.
        Picture after = withoutNames(pictureOf(target), {QString(markerName)});
        QVERIFY2(after == own, qPrintable(describe(own, after)));
        QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), theirs);
        QVERIFY2(stampsOf(source, theirs) == stamps, qPrintable(describe(stamps, stampsOf(source, theirs))));
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
    }

    // A kill at every point of both methods that leave the person's entries
    // where they are: the next start puts Tavern's own entries in one place,
    // complete, the settings name it, and the person's entries are still in
    // the old folder, byte for byte, with the same times and inodes.
    void aKilledMoveLeavesTheirEntriesAlone_data()
    {
        QTest::addColumn<bool>("acrossDisks");
        QTest::addColumn<bool>("intoEmpty");
        QTest::addColumn<QString>("point");
        QStringList gather{"move-recorded", "move-staged"};
        for (int entry = 1; entry <= 6; ++entry)
            gather << QString("move-gathering:%1").arg(entry);
        gather << "move-gathered" << "move-placed" << "move-switched" << "move-done";
        for (const QString &point : gather) {
            QTest::newRow(qPrintable("entries, " + point)) << false << false << point;
            QTest::newRow(qPrintable("entries into an empty folder, " + point)) << false << true << point;
        }
        for (const char *point : {"move-recorded", "move-staged", "move-copying:1", "move-copying:6", "move-copying:12", "move-compared",
                                  "move-marked", "move-placed", "move-switched", "move-removing:1", "move-removing:4", "move-done"}) {
            QTest::newRow(qPrintable(QString("copy, %1").arg(point))) << true << false << QString(point);
            QTest::newRow(qPrintable(QString("copy into an empty folder, %1").arg(point))) << true << true << QString(point);
        }
    }

    void aKilledMoveLeavesTheirEntriesAlone()
    {
        QFETCH(bool, acrossDisks);
        QFETCH(bool, intoEmpty);
        QFETCH(QString, point);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = (acrossDisks ? shm.path() : user.path("old")) + "/games";
        const QString target = user.path("new/gamez");
        makeFolder(source);
        const QStringList theirs = addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QVERIFY(writeFile(user.path("new/theirs.txt"), "someone else's"));
        if (intoEmpty)
            QVERIFY(QDir().mkpath(target));
        const quint64 emptyInode = intoEmpty ? inodeOf(target) : 0;
        const Picture own = withoutNames(pictureOf(source), theirs);
        const Picture stamps = stampsOf(source, theirs);
        Run run = tavernRun(user, {"folder", "--move", target, "--json"}, point);
        QVERIFY2(run.killed, qPrintable(QString("not killed at %1: %2 %3").arg(point, run.out, run.err)));
        // The person's entries, whatever the move had done by then.
        QVERIFY2(stampsOf(source, theirs) == stamps, qPrintable(describe(stamps, stampsOf(source, theirs))));

        // The next start, of any command.
        run = tavernRun(user, {"folder", "--json"});
        QCOMPARE(run.exitCode, 0);
        QVERIFY2(!run.json().contains("problem"), run.out.constData());
        const QString now = run.json().value("folder").toString();
        QVERIFY2(now == source || now == target, qPrintable(now));
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), now);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        Picture after = withoutNames(pictureOf(now), theirs);
        if (now == target && acrossDisks)
            after[QString(markerName)] = own.at(QString(markerName));
        after.erase(".hearthstone.tavern/lock");
        QVERIFY2(after == own, qPrintable(point + ":\n" + describe(own, after)));
        QVERIFY(!QFileInfo::exists(now + "/.hearthstone.tavern/lock"));
        QCOMPARE(readFile(now + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
        // Nothing of Tavern's on the other side.
        if (now == target) {
            QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), theirs);
        } else if (intoEmpty) {
            QCOMPARE(everythingUnder(target), QStringList());
            QCOMPARE(inodeOf(target), emptyInode);
        } else {
            QVERIFY2(!QFileInfo::exists(target), qPrintable(point + ": " + everythingUnder(target).join(", ")));
        }
        const Picture stampsAfter = stampsOf(source, theirs);
        QVERIFY2(stampsAfter == stamps, qPrintable(point + ":\n" + describe(stamps, stampsAfter)));
        QCOMPARE(readFile(user.path("new/theirs.txt")), QByteArray("someone else's"));
        QStringList beside = QDir(user.path("new")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        beside.removeAll("gamez");
        QCOMPARE(beside, QStringList{"theirs.txt"});
        QCOMPARE(QDir(QFileInfo(user.settings()).absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{"settings.json"});
        // And it moves on without trouble.
        run = tavernRun(user, {"folder", "--move", user.path("third/Tavern"), "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), user.path("third/Tavern"));
        QVERIFY2(stampsOf(source, theirs) == stamps, qPrintable(describe(stamps, stampsOf(source, theirs))));
    }

    // The check that the old folder did not change while it was copied
    // looks only at Tavern's own entries: the person writing their own file,
    // adding one beside Tavern's or removing one meanwhile does not stop the
    // move, and none of it is named as left behind.
    void theirChangesDuringACopyDoNotStopIt()
    {
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = shm.path() + "/games";
        makeFolder(source);
        addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture own = withoutNames(pictureOf(source), {".hidden-config", "bliz", "photo.jpg"});
        bool touched = false;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("gamez");
        request.checkpoint = [&](QStringView point) {
            if (point != u"move-copying" || touched)
                return;
            touched = true;
            QVERIFY(writeFile(source + "/bliz/notes.txt", "rewritten while the copy ran"));
            QVERIFY(writeFile(source + "/added-meanwhile.txt", "new"));
            QVERIFY(QFile::remove(source + "/photo.jpg"));
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(touched);
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        QVERIFY2(outcome.error.isEmpty(), qPrintable(outcome.error));
        QVERIFY(outcome.copied);
        QCOMPARE(outcome.kept, (QStringList{".hidden-config", "bliz", "photo.jpg"}));
        Picture after = pictureOf(user.path("gamez"));
        after[QString(markerName)] = own.at(QString(markerName));
        QVERIFY2(after == own, qPrintable(describe(own, after)));
        QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot),
                 (QStringList{".hidden-config", "added-meanwhile.txt", "bliz"}));
        QCOMPARE(readFile(source + "/bliz/notes.txt"), QByteArray("rewritten while the copy ran"));
    }

    // The person's odd entries: a link to a folder elsewhere, a FIFO (an
    // open for reading would wait for a writer forever), a folder nobody may
    // read and one that holds a mount point of its own are never opened,
    // followed, renamed or changed; only Tavern's own entries are looked at.
    void aMoveDoesNotLookIntoTheirOddEntries_data()
    {
        QTest::addColumn<bool>("acrossDisks");
        QTest::newRow("one file system") << false;
        QTest::newRow("across file systems") << true;
    }

    void aMoveDoesNotLookIntoTheirOddEntries()
    {
        QFETCH(bool, acrossDisks);
        FakeUser user;
        QTemporaryDir shm(QStringLiteral("/dev/shm/tavern-move-XXXXXX"));
        QVERIFY(shm.isValid());
        const QString source = (acrossDisks ? shm.path() : user.path("old")) + "/games";
        const QString target = user.path("gamez");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        QVERIFY(writeFile(user.path("outside/secret.txt"), "elsewhere"));
        QVERIFY(::symlink(QFile::encodeName(user.path("outside")).constData(), QFile::encodeName(source + "/link-out").constData()) == 0);
        QVERIFY(::symlink("/nonexistent/place", QFile::encodeName(source + "/dangling").constData()) == 0);
        QVERIFY(::mkfifo(QFile::encodeName(source + "/pipe").constData(), 0600) == 0);
        QVERIFY(writeFile(source + "/locked/inner/file.txt", "locked away"));
        QVERIFY(::chmod(QFile::encodeName(source + "/locked/inner").constData(), 0) == 0);
        QVERIFY(::chmod(QFile::encodeName(source + "/locked").constData(), 0) == 0);
        const QStringList theirs{"dangling", "link-out", "locked", "pipe"};
        const Picture stamps = stampsOf(source, theirs);
        const Picture outside = stampsOf(user.root.path(), {"outside"});
        const QString logger = syscallLogger();
        Run run;
        QStringList logged;
        if (!logger.isEmpty()) {
            int exitCode = -1;
            logged = loggedSyscalls(user, {"folder", "--move", target, "--json"}, &exitCode);
            run.exitCode = exitCode;
        } else {
            run = tavernRun(user, {"folder", "--move", target, "--json"}, {}, 60000);
        }
        QCOMPARE(run.exitCode, 0);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), target);
        QVERIFY2(stampsOf(source, theirs) == stamps, qPrintable(describe(stamps, stampsOf(source, theirs))));
        QVERIFY(stampsOf(user.root.path(), {"outside"}) == outside);
        QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), theirs);
        // No rename and no flush ever named one of them.
        for (const QString &line : logged)
            for (const QString &name : theirs + QStringList{"outside"})
                QVERIFY2(!line.contains("/" + name), qPrintable(line));
        // Unlocked again for the comparison: the locked tree is as it was.
        QVERIFY(::chmod(QFile::encodeName(source + "/locked").constData(), 0700) == 0);
        QVERIFY(::chmod(QFile::encodeName(source + "/locked/inner").constData(), 0700) == 0);
        QCOMPARE(readFile(source + "/locked/inner/file.txt"), QByteArray("locked away"));
        QCOMPARE(readFile(target + "/hearthstone/token"), QByteArray("MADE-UP-TOKEN-BYTES"));
    }

    // Cancelled while Tavern's entries are gathered: every entry goes back,
    // the old folder is as it was (its own times too), and nothing is left
    // beside the new place.
    void aCancelledGatherLeavesTheFolderAsItWas()
    {
        FakeUser user;
        const QString source = user.path("games");
        const QString target = user.path("gamez");
        makeFolder(source);
        const QStringList theirs = addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const Picture before = pictureOf(source);
        const Picture stamps = stampsOf(source, theirs);
        struct stat rootBefore{};
        QVERIFY(::stat(QFile::encodeName(source).constData(), &rootBefore) == 0);
        std::atomic<bool> stop{false};
        int gathered = 0;
        QStringList kept;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = target;
        request.stop = &stop;
        request.onKept = [&kept](const QString &, const QStringList &names) { kept = names; };
        request.checkpoint = [&](QStringView point) {
            if (point == u"move-gathering" && ++gathered == 3)
                stop.store(true);
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY(outcome.cancelled);
        QCOMPARE(kept, theirs);
        QCOMPARE(gathered, 3);
        const Picture now = pictureOf(source);
        QVERIFY2(now == before, qPrintable(describe(before, now)));
        QVERIFY2(stampsOf(source, theirs) == stamps, qPrintable(describe(stamps, stampsOf(source, theirs))));
        struct stat rootAfter{};
        QVERIFY(::stat(QFile::encodeName(source).constData(), &rootAfter) == 0);
        QCOMPARE(rootAfter.st_mtim.tv_sec, rootBefore.st_mtim.tv_sec);
        QCOMPARE(rootAfter.st_mtim.tv_nsec, rootBefore.st_mtim.tv_nsec);
        QVERIFY(!QFileInfo::exists(target));
        QCOMPARE(QDir(user.root.path()).entryList({".gamez*"}, QDir::AllEntries | QDir::Hidden), QStringList());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), source);
        QVERIFY(!user.settingsObject().contains("folderMove"));
        QVERIFY(!QFileInfo::exists(source + "/.hearthstone.tavern/lock"));
    }

    // A move that is running holds the old folder's lock: a start meanwhile
    // touches nothing and says a move is running.
    void aRecoveryWaitsForAGatherThatRuns()
    {
        FakeUser user;
        const QString source = user.path("games");
        makeFolder(source);
        const QStringList theirs = addTheirs(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        Recovery seen;
        bool looked = false;
        MoveRequest request;
        request.settingsPath = user.settings();
        request.to = user.path("gamez");
        request.checkpoint = [&](QStringView point) {
            if (point == u"move-gathering" && !looked) {
                looked = true;
                seen = recoverInterrupted(user.settings());
            }
        };
        const MoveOutcome outcome = moveFolder(request);
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        QVERIFY(looked);
        QVERIFY(seen.moving);
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), user.path("gamez"));
        QCOMPARE(QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), theirs);
    }

    // A folder that cannot be used as it is, but whose new subfolder can:
    // the check names that subfolder only once it passed the same check.
    void aRefusedFolderSuggestsANewOneInside_data()
    {
        QTest::addColumn<QString>("setup");
        QTest::addColumn<QString>("refusal");
        QTest::addColumn<QString>("suggestion");
        QTest::newRow("someone's folder") << "foreign" << "foreign" << "Documents/Tavern";
        QTest::newRow("Tavern taken by a file") << "foreign-file" << "foreign" << "Documents/Tavern-2";
        QTest::newRow("Tavern taken by someone's folder") << "foreign-folder" << "foreign" << "Documents/Tavern-3";
        QTest::newRow("Tavern a link") << "foreign-link" << "foreign" << "Documents/Tavern-2";
        QTest::newRow("Tavern a Tavern folder") << "foreign-tavern" << "foreign" << "Documents/Tavern";
        QTest::newRow("the home folder") << "home" << "home" << "Tavern";
        QTest::newRow("a move into a full folder") << "move-full" << "not-empty" << "gamez/Tavern";
        QTest::newRow("a move, Tavern a Tavern folder") << "move-tavern" << "not-empty" << "gamez/Tavern-2";
        QTest::newRow("the subfolder fails too") << "no-links" << "foreign" << "";
        QTest::newRow("a folder that holds home") << "contains-home" << "contains-home" << "";
    }

    void aRefusedFolderSuggestsANewOneInside()
    {
        QFETCH(QString, setup);
        QFETCH(QString, refusal);
        QFETCH(QString, suggestion);
        FakeUser user;
        const QString current = user.path("games");
        CheckContext context;
        QString path = user.home() + "/Documents";
        if (setup.startsWith("move")) {
            makeFolder(current);
            context.purpose = CheckContext::Purpose::Move;
            context.currentFolder = current;
            path = user.home() + "/gamez";
            QVERIFY(writeFile(path + "/mine.txt", "mine"));
            if (setup == "move-tavern")
                makeFolder(path + "/Tavern");
        } else if (setup == "home") {
            path = user.home();
        } else if (setup == "contains-home") {
            path = QFileInfo(user.home()).absolutePath();
        } else {
            QVERIFY(writeFile(path + "/letter.txt", "mine"));
            if (setup == "foreign-file")
                QVERIFY(writeFile(path + "/Tavern", "a file"));
            if (setup == "foreign-folder") {
                QVERIFY(writeFile(path + "/Tavern/mine.txt", "mine"));
                QVERIFY(writeFile(path + "/Tavern-2/mine.txt", "mine"));
            }
            if (setup == "foreign-link")
                QVERIFY(::symlink(QFile::encodeName(user.path("elsewhere")).constData(), QFile::encodeName(path + "/Tavern").constData()) == 0);
            if (setup == "foreign-tavern")
                makeFolder(path + "/Tavern");
            if (setup == "no-links")
                context.probe = noLinks;
        }
        const QStringList before = everythingUnder(user.root.path());
        const FolderCheck check = checkFolder(path, context);
        QCOMPARE(nameOf(check.refusal), refusal);
        QCOMPARE(check.suggestion, suggestion.isEmpty() ? QString() : user.home() + "/" + suggestion);
        // The check made nothing, the suggestion's neither.
        QCOMPARE(everythingUnder(user.root.path()), before);
        if (!suggestion.isEmpty()) {
            const FolderCheck again = checkFolder(check.suggestion, context);
            QVERIFY2(again.ok(), qPrintable(nameOf(again.refusal)));
        }
        // The command line: the same suggestion, with the command that uses
        // it, and choosing it works.
        if (setup.startsWith("move") || setup == "no-links" || setup == "contains-home")
            return;
        Run run = tavernRun(user, {"folder", "--set", path, "--json"});
        QCOMPARE(run.exitCode, 1);
        const QJsonObject refused = jsonOf(run.err);
        QCOMPARE(refused.value("kind").toString(), refusal);
        QCOMPARE(refused.value("suggestion").toString(), check.suggestion);
        QVERIFY2(refused.value("error").toString().endsWith(QString("%1. To use it: tavern folder --set %2").arg(shownPath(check.suggestion), check.suggestion)),
                 qPrintable(refused.value("error").toString()));
        run = tavernRun(user, {"folder", "--set", check.suggestion, "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
        QCOMPARE(user.settingsObject().value("tavernFolder").toString(), check.suggestion);
    }

    // A target that is a disk's own top folder: refused by the check
    // already (before any confirmation), with a new folder inside it as the
    // suggestion; a path with a space is quoted in the command.
    void aMountPointTargetSuggestsAFolderInside()
    {
        if (!namespacesWork())
            QSKIP("no unprivileged mount namespaces here (unshare -rm)");
        FakeUser user;
        const QString source = user.path("games");
        makeFolder(source);
        QVERIFY(chooseFolder(user.settings(), source, true).ok);
        const QString disk = user.path("my disk");
        QVERIFY(QDir().mkpath(disk));
        const QString mount = QStringLiteral("mount -t tmpfs tmpfs '%1'").arg(disk);
        Run run = tavernInNamespace(user, mount, {"folder", "--move", disk, "--json"});
        QCOMPARE(run.exitCode, 1);
        const QJsonObject refused = jsonOf(run.err);
        QCOMPARE(refused.value("kind").toString(), QString("target-is-mount"));
        QCOMPARE(refused.value("suggestion").toString(), disk + "/Tavern");
        QVERIFY2(refused.value("error").toString().endsWith(QString("To use it: tavern folder --move '%1/Tavern'").arg(disk)),
                 qPrintable(refused.value("error").toString()));
        // The suggested folder itself, on that disk: moved there.
        run = tavernInNamespace(user, mount, {"folder", "--move", disk + "/Tavern", "--json"});
        QVERIFY2(run.exitCode == 0, run.err.constData());
    }
};

QTEST_GUILESS_MAIN(LocationsTests)
#include "tst_locations.moc"
