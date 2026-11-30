// SPDX-License-Identifier: GPL-3.0-or-later
#include "foldercheck.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "dirhandle.h"
#include "space.h"

namespace tavern::locations {

namespace {

QByteArray native(const QString &path)
{
    return QFile::encodeName(path);
}

QString systemText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

// The nearest existing folder at or above `path`.
QString existingAncestor(const QString &path)
{
    QString at = path;
    while (at != QLatin1String("/")) {
        struct stat status{};
        if (::lstat(native(at).constData(), &status) == 0)
            return at;
        at = QFileInfo(at).absolutePath();
    }
    return at;
}

// `path` with the links of its existing part resolved, the rest appended.
QString realPathOf(const QString &path)
{
    const QString existing = existingAncestor(path);
    const QString canonical = QFileInfo(existing).canonicalFilePath();
    if (canonical.isEmpty())
        return path;
    const QString rest = path.mid(existing.size());
    return QDir::cleanPath(canonical + rest);
}

bool sameDevice(const QString &a, const QString &b)
{
    struct stat first{}, second{};
    return ::stat(native(a).constData(), &first) == 0 && ::stat(native(b).constData(), &second) == 0 && first.st_dev == second.st_dev;
}

} // namespace

// The probe (see the header), made in `where` and removed again.
ProbeResult probeFileSystem(const QString &where)
{
    ProbeResult result;
    const QString name = QStringLiteral(".tavern-probe-%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'));
    const QString root = where + QLatin1Char('/') + name;
    const QByteArray rootPath = native(root);
    // The folder's own times, put back afterwards: an empty folder that was
    // there stays as it was.
    struct stat before{};
    const bool timed = ::stat(native(where).constData(), &before) == 0;
    if (::mkdir(rootPath.constData(), 0700) != 0) {
        result.refusal = Finding::NotWritable;
        result.detail = QStringLiteral("mkdir %1: %2").arg(root, systemText(errno));
        return result;
    }
    const QByteArray file = rootPath + "/file", link = rootPath + "/link", symlink = rootPath + "/symlink";
    const QByteArray left = rootPath + "/left", right = rootPath + "/right";
    const int fd = ::open(file.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0 || ::write(fd, "tavern\n", 7) != 7) {
        result.refusal = Finding::NotWritable;
        result.detail = QStringLiteral("write %1/file: %2").arg(root, systemText(errno));
    }
    if (fd >= 0)
        ::close(fd);
    if (result.refusal == Finding::None && ::link(file.constData(), link.constData()) != 0) {
        result.refusal = Finding::NoHardLinks;
        result.detail = QStringLiteral("link %1/file: %2").arg(root, systemText(errno));
    }
    if (result.refusal == Finding::None && ::symlink("file", symlink.constData()) != 0) {
        result.refusal = Finding::NoSymlinks;
        result.detail = QStringLiteral("symlink in %1: %2").arg(root, systemText(errno));
    }
    if (result.refusal == Finding::None && ::mkdir(left.constData(), 0700) == 0 && ::mkdir(right.constData(), 0700) == 0)
        result.exchange = ::renameat2(AT_FDCWD, left.constData(), AT_FDCWD, right.constData(), RENAME_EXCHANGE) == 0;
    for (const QByteArray &entry : {file, link, symlink})
        ::unlink(entry.constData());
    ::rmdir(left.constData());
    ::rmdir(right.constData());
    if (::rmdir(rootPath.constData()) != 0 && result.refusal == Finding::None) {
        result.refusal = Finding::NotWritable;
        result.detail = QStringLiteral("rmdir %1: %2").arg(root, systemText(errno));
    } else if (timed) {
        const struct timespec times[2] = {before.st_atim, before.st_mtim};
        static_cast<void>(::utimensat(AT_FDCWD, native(where).constData(), times, 0));
    }
    return result;
}

qint64 freeBytesAt(const QString &path)
{
    struct statvfs info{};
    if (::statvfs(native(path).constData(), &info) != 0)
        return -1;
    return qint64(info.f_bavail) * qint64(info.f_frsize);
}

namespace {

// The room the check counts with: the disk's own (freeBytesAt), or the
// amount a test declares for every disk (the header's testing aid).
qint64 roomAt(const QString &where)
{
    bool number = false;
    const qint64 declared = qEnvironmentVariable("TAVERN_TEST_FREE_BYTES").toLongLong(&number);
    return number && declared >= 0 ? declared : freeBytesAt(where);
}

QString sideOf(const QString &gameDirectory)
{
    const QFileInfo info(gameDirectory);
    return info.absolutePath() + QStringLiteral("/.") + info.fileName() + QStringLiteral(".tavern");
}

} // namespace

QString nameOf(Finding finding)
{
    switch (finding) {
    case Finding::None: return QStringLiteral("none");
    case Finding::NotAbsolute: return QStringLiteral("not-absolute");
    case Finding::Root: return QStringLiteral("root");
    case Finding::Home: return QStringLiteral("home");
    case Finding::ContainsHome: return QStringLiteral("contains-home");
    case Finding::ThroughLink: return QStringLiteral("through-link");
    case Finding::InsideGame: return QStringLiteral("inside-game");
    case Finding::InsideStore: return QStringLiteral("inside-store");
    case Finding::SameAsCurrent: return QStringLiteral("same-as-current");
    case Finding::InsideCurrent: return QStringLiteral("inside-current");
    case Finding::ContainsCurrent: return QStringLiteral("contains-current");
    case Finding::NotADirectory: return QStringLiteral("not-a-directory");
    case Finding::Foreign: return QStringLiteral("foreign");
    case Finding::NotEmpty: return QStringLiteral("not-empty");
    case Finding::TargetIsMount: return QStringLiteral("target-is-mount");
    case Finding::NotWritable: return QStringLiteral("not-writable");
    case Finding::NoHardLinks: return QStringLiteral("no-hard-links");
    case Finding::NoSymlinks: return QStringLiteral("no-symlinks");
    case Finding::NoRoom: return QStringLiteral("no-room");
    case Finding::LittleRoom: return QStringLiteral("little-room");
    }
    return QStringLiteral("unknown");
}

QString sentenceOf(Finding finding, const QString &shown, const QString &real)
{
    switch (finding) {
    case Finding::None: return {};
    case Finding::NotAbsolute: return QStringLiteral("give the folder as a full path, starting at /");
    case Finding::Root: return QStringLiteral("/ is the top of the whole system; choose a folder of your own");
    case Finding::Home: return QStringLiteral("%1 is your home folder itself; choose a folder inside it").arg(shown);
    case Finding::ContainsHome: return QStringLiteral("%1 holds your home folder; choose a folder inside your home instead").arg(shown);
    case Finding::ThroughLink:
        return QStringLiteral("%1 leads through a link to %2; choose %2 itself if that is where the game should go").arg(shown, real);
    case Finding::InsideGame: return QStringLiteral("%1 lies inside the game's own files; choose a folder outside them").arg(shown);
    case Finding::InsideStore: return QStringLiteral("%1 lies inside Tavern's download store; choose a folder outside it").arg(shown);
    case Finding::SameAsCurrent: return QStringLiteral("Tavern already keeps everything in %1").arg(shown);
    case Finding::InsideCurrent: return QStringLiteral("%1 lies inside the Tavern folder itself; choose a folder outside it").arg(shown);
    case Finding::ContainsCurrent:
        return QStringLiteral("%1 holds the Tavern folder; choose an empty folder or a new one").arg(shown);
    case Finding::NotADirectory: return QStringLiteral("%1 is a file, not a folder").arg(shown);
    case Finding::Foreign:
        return QStringLiteral("%1 already holds other files; choose an empty folder or a new one, so nothing of yours gets mixed in").arg(shown);
    case Finding::NotEmpty: return QStringLiteral("%1 is not empty; choose an empty folder or a new one").arg(shown);
    case Finding::TargetIsMount:
        return QStringLiteral("%1 is a disk's own top folder (a mount point); choose a new folder inside it").arg(shown);
    case Finding::NotWritable: return QStringLiteral("Tavern may not write in %1").arg(shown);
    case Finding::NoHardLinks:
        return QStringLiteral("the disk of %1 cannot link files, which Tavern needs to update the game; choose a folder on another disk").arg(shown);
    case Finding::NoSymlinks:
        return QStringLiteral("the disk of %1 cannot hold links, which the game needs for its login; choose a folder on another disk").arg(shown);
    case Finding::NoRoom: return QStringLiteral("there is not enough free space for the game in %1").arg(shown);
    case Finding::LittleRoom:
        return QStringLiteral("the game fits in %1, but the download needs a little more room for a while").arg(shown);
    }
    return {};
}

QString keptSentence(const QStringList &names, const QString &where, bool stayed)
{
    if (names.isEmpty())
        return {};
    const QString verb = names.size() == 1 ? (stayed ? QStringLiteral("is not Tavern's and stayed") : QStringLiteral("is not Tavern's and stays"))
                                           : (stayed ? QStringLiteral("are not Tavern's and stayed") : QStringLiteral("are not Tavern's and stay"));
    QString list;
    switch (names.size()) {
    case 1: list = names.at(0); break;
    case 2: list = QStringLiteral("%1 and %2").arg(names.at(0), names.at(1)); break;
    case 3: list = QStringLiteral("%1, %2 and %3").arg(names.at(0), names.at(1), names.at(2)); break;
    default: list = QStringLiteral("%1, %2, %3 and %4 more").arg(names.at(0), names.at(1), names.at(2)).arg(names.size() - 3); break;
    }
    return QStringLiteral("%1 %2 in %3.").arg(list, verb, where);
}

qint64 ownBytes(const QString &folder)
{
    qint64 total = 0;
    const QStringList names = QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QString &name : names) {
        if (!isOwnName(name))
            continue;
        const QString path = folder + QLatin1Char('/') + name;
        struct stat status{};
        if (::lstat(native(path).constData(), &status) != 0)
            continue;
        if (S_ISDIR(status.st_mode))
            total += treeBytes(path);
        else if (S_ISREG(status.st_mode))
            total += qint64(status.st_size);
    }
    return total;
}

qint64 treeBytes(const QString &path)
{
    qint64 total = 0;
    QDirIterator it(path, QDir::Files | QDir::Hidden | QDir::System | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        if (!info.isSymLink())
            total += info.size();
    }
    return total;
}

namespace {

// Whether the existing folder `path` is a mount point: its parent is on
// another mount (dirhandle.h sameMount).
bool isMountPoint(const QString &path)
{
    const fs::Fd folder(::open(native(path).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    const fs::Fd parent(::open(native(QFileInfo(path).absolutePath()).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    return folder.valid() && parent.valid() && !fs::sameMount(parent.get(), folder.get());
}

FolderCheck checkOne(const QString &path, const CheckContext &context)
{
    FolderCheck check;
    const bool moving = context.purpose == CheckContext::Purpose::Move;
    if (!path.startsWith(QLatin1Char('/')) && !path.startsWith(QLatin1Char('~'))) {
        check.asked = path;
        check.refusal = Finding::NotAbsolute;
        return check;
    }
    check.asked = absolutePath(path);
    check.real = realPathOf(check.asked);
    const QString home = QDir::cleanPath(QDir::homePath());
    const QString realHome = realPathOf(home);
    const auto refuse = [&check](Finding finding) {
        check.refusal = finding;
        return check;
    };
    if (check.asked == QLatin1String("/") || check.real == QLatin1String("/"))
        return refuse(Finding::Root);
    if (check.asked == home || check.real == realHome)
        return refuse(Finding::Home);
    if (isSameOrBelow(home, check.asked) || isSameOrBelow(realHome, check.real))
        return refuse(Finding::ContainsHome);
    // The home directory itself may be reached through a link (/home ->
    // /var/home): a folder inside it is not "elsewhere".
    QString expected = check.asked;
    if (isSameOrBelow(check.asked, home))
        expected = QDir::cleanPath(realHome + check.asked.mid(home.size()));
    if (check.real != expected && check.real != check.asked)
        return refuse(Finding::ThroughLink);

    for (const Places &places : context.protectedPlaces) {
        for (const QString &game : {places.gameDirectory, places.gameDirectory.isEmpty() ? QString() : sideOf(places.gameDirectory),
                                    places.gameHome})
            if (!game.isEmpty() && (isSameOrBelow(check.asked, game) || isSameOrBelow(check.real, realPathOf(game))))
                return refuse(Finding::InsideGame);
        if (!places.store.isEmpty() && (isSameOrBelow(check.asked, places.store) || isSameOrBelow(check.real, realPathOf(places.store))))
            return refuse(Finding::InsideStore);
    }
    if (moving && !context.currentFolder.isEmpty()) {
        const QString current = realPathOf(context.currentFolder);
        if (check.real == current)
            return refuse(Finding::SameAsCurrent);
        if (isSameOrBelow(check.real, current))
            return refuse(Finding::InsideCurrent);
        if (isSameOrBelow(current, check.real))
            return refuse(Finding::ContainsCurrent);
    }

    const FolderContents contents = lookInto(check.asked);
    check.exists = contents.exists;
    if (contents.exists && !contents.directory)
        return refuse(Finding::NotADirectory);
    check.tavernFolder = contents.tavern();
    check.holdsGame = contents.installState;
    if (moving && !context.currentFolder.isEmpty()) {
        // What stays in the folder in use (foldermove.h): named before the
        // move, never looked below.
        check.kept = lookInto(context.currentFolder).foreign;
        check.kept.sort();
    }
    if (contents.exists && !contents.empty) {
        if (moving)
            return refuse(Finding::NotEmpty);
        // A folder with something in it is taken only on positive evidence
        // that it is Tavern's (places.h lookInto): a directory that merely
        // has one of Tavern's ordinary names is someone else's. Other entries in a Tavern folder stay where they are and are
        // named; a move refuses to take them along (foldermove.h).
        if (!contents.evidence())
            return refuse(Finding::Foreign);
        check.foreign = contents.foreign;
    }
    if (moving && contents.exists && isMountPoint(check.asked))
        return refuse(Finding::TargetIsMount);

    const QString where = contents.exists ? check.asked : existingAncestor(check.asked);
    const ProbeResult probed = context.probe ? context.probe(where) : probeFileSystem(where);
    check.exchangeSupported = probed.exchange;
    check.detail = probed.detail;
    if (probed.refusal != Finding::None)
        return refuse(probed.refusal);

    check.freeBytes = context.freeSpace ? context.freeSpace(where) : roomAt(where);
    if (moving) {
        check.sameFileSystem = !context.currentFolder.isEmpty() && sameDevice(context.currentFolder, where)
                               // An empty folder that is a mount point is another file system.
                               && (!contents.exists || sameDevice(context.currentFolder, check.asked));
        check.neededBytes = check.sameFileSystem ? 0 : ownBytes(context.currentFolder);
    } else {
        check.neededBytes = check.holdsGame ? 0 : gameBytes;
        check.downloadBytes = check.holdsGame ? 0 : downloadBytes;
    }
    if (check.freeBytes >= 0 && check.freeBytes < check.neededBytes)
        return refuse(Finding::NoRoom);
    if (check.freeBytes >= 0 && check.freeBytes < check.neededBytes + check.downloadBytes)
        check.warning = Finding::LittleRoom;
    return check;
}

// The names a new Tavern folder is given inside another: Tavern, then
// Tavern-2, Tavern-3, ...
constexpr int nameCount = 99;

QString numberedName(const QString &parent, int number)
{
    const QString name = number == 1 ? QStringLiteral("Tavern") : QStringLiteral("Tavern-%1").arg(number);
    return QDir::cleanPath(parent + QLatin1Char('/') + name);
}

// Whether `candidate` is free for a new Tavern folder: not there, or an
// empty folder, or (a choice) a Tavern folder already; never a link.
bool nameIsFree(const QString &candidate, bool moving)
{
    const FolderContents there = lookInto(candidate);
    struct stat status{};
    const bool link = ::lstat(native(candidate).constData(), &status) == 0 && S_ISLNK(status.st_mode);
    return !there.exists || (!link && there.directory && (there.empty || (!moving && there.evidence())));
}

// The suggestion of the header: the first free name inside the folder
// asked for, offered only when it passes the check itself.
QString suggestionFor(const FolderCheck &check, const CheckContext &context)
{
    const bool moving = context.purpose == CheckContext::Purpose::Move;
    for (int number = 1; number <= nameCount; ++number) {
        const QString candidate = numberedName(check.asked, number);
        if (!nameIsFree(candidate, moving))
            continue;
        const FolderCheck again = checkOne(candidate, context);
        return again.ok() ? again.asked : QString();
    }
    return {};
}

} // namespace

FolderCheck checkFolder(const QString &path, const CheckContext &context)
{
    FolderCheck check = checkOne(path, context);
    switch (check.refusal) {
    case Finding::Home:
    case Finding::Foreign:
    case Finding::NotEmpty:
    case Finding::TargetIsMount: check.suggestion = suggestionFor(check, context); break;
    default: break;
    }
    return check;
}

QString proposedFolder()
{
    // A Games folder that is a link to another disk is proposed where it
    // leads, as the check would refuse the path through the link
    // (through-link) and name that place instead. The home directory itself
    // may be reached through a link (/home -> /var/home); that one is kept.
    const QString home = QDir::cleanPath(QDir::homePath());
    const QString games = gamesFolder();
    QString parent = games;
    const QString real = realPathOf(games);
    if (isSameOrBelow(games, home)) {
        const QString expected = QDir::cleanPath(realPathOf(home) + games.mid(home.size()));
        if (real != expected && real != games)
            parent = real;
    } else if (real != games) {
        parent = real;
    }
    for (int number = 1; number <= nameCount; ++number) {
        const QString candidate = numberedName(parent, number);
        if (nameIsFree(candidate, false))
            return candidate;
    }
    // Every name taken: the plain proposal, which the check then refuses
    // with its own suggestion.
    return numberedName(parent, 1);
}

} // namespace tavern::locations
