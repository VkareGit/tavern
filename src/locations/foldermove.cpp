// SPDX-License-Identifier: GPL-3.0-or-later
#include "foldermove.h"

#include "canceltoken.h"
#include "filetree.h"
#include "installlock.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRandomGenerator>

#include <cerrno>
#include <cstring>
#include <memory>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::locations {

namespace {

constexpr char lockFileName[] = "lock";

QByteArray native(const QString &path)
{
    return QFile::encodeName(path);
}

QString systemText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

struct Identity {
    bool exists = false;
    quint64 device = 0;
    quint64 inode = 0;
};

Identity identityOf(const QString &path)
{
    struct stat status{};
    if (::lstat(native(path).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return {};
    return Identity{true, quint64(status.st_dev), quint64(status.st_ino)};
}

QString gameDirectoryOf(const QString &folder)
{
    return folder + QLatin1Char('/') + QLatin1String(gameDirectoryName);
}

QString sideNameOf()
{
    return QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern");
}

void hit(const std::function<void(QStringView)> &checkpoint, QStringView point)
{
    if (checkpoint)
        checkpoint(point);
}

// The game directory's lock of a folder that exists. The lock's own code
// would make the side directory (and with it the folder) when the folder is
// gone; a recovery must never bring a moved folder back that way.
struct HeldLock {
    std::unique_ptr<launch::InstallLock> lock;
    QString kind;
    QString error;
};

HeldLock lockFolder(const QString &folder, const QString &command)
{
    HeldLock held;
    if (!identityOf(folder).exists) {
        held.kind = QStringLiteral("io");
        held.error = QStringLiteral("%1 is not there").arg(folder);
        return held;
    }
    auto taken = launch::InstallLock::acquire(gameDirectoryOf(folder), launch::LockPurpose::Install, command);
    if (!taken) {
        held.kind = launch::nameOf(taken.failure().kind);
        held.error = taken.failure().message;
        return held;
    }
    held.lock = std::make_unique<launch::InstallLock>(std::move(taken).value());
    return held;
}

// Takes and releases the lock of a folder whose lock file came with it
// (a rename moves the held lock's file along): the release removes the file
// and the side directory, if nothing else is in it.
void tidyMovedLock(const QString &folder)
{
    const QString side = folder + QLatin1Char('/') + sideNameOf();
    if (!QFileInfo::exists(side + QLatin1Char('/') + QLatin1String(lockFileName)))
        return;
    auto taken = launch::InstallLock::acquire(gameDirectoryOf(folder), launch::LockPurpose::Install, QStringLiteral("tavern folder"));
    if (taken)
        taken.value().release();
}

// An exclusive flock(2) on the folder itself: the directory that holds the
// game directory and the saved login, which a login and a logout lock while
// they write or remove the token (src/game/tokenplace.h). Held from before
// the journal to the switch, so no login lands in the old folder after its
// token was copied.
class FolderFlock {
public:
    explicit FolderFlock(const QString &folder)
        : m_fd(::open(native(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC))
    {
        while (m_fd >= 0 && ::flock(m_fd, LOCK_EX) != 0 && errno == EINTR) {
        }
    }
    ~FolderFlock() { release(); }
    FolderFlock(const FolderFlock &) = delete;
    FolderFlock &operator=(const FolderFlock &) = delete;
    void release()
    {
        if (m_fd >= 0)
            ::close(m_fd);
        m_fd = -1;
    }

private:
    int m_fd = -1;
};

QString newMoveId()
{
    return QStringLiteral("%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'));
}

// Whether a relative path is the held lock of the side directory, which a
// copy leaves behind.
bool isLockEntry(const QString &relative)
{
    return relative == sideNameOf() + QLatin1Char('/') + QLatin1String(lockFileName);
}

struct Copied {
    QString error;
    bool cancelled = false;
    qint64 bytes = 0;
    qint64 files = 0;
};

// A link's own text, not where it leads (a relative link leads elsewhere
// from the copy, by design).
QByteArray linkText(const QString &path)
{
    QByteArray text(4096, Qt::Uninitialized);
    const ssize_t length = ::readlink(native(path).constData(), text.data(), std::size_t(text.size()));
    if (length < 0 || length >= text.size())
        return {};
    text.truncate(length);
    return text;
}

bool cancelledNow(const CancelToken *cancel)
{
    return cancel && cancel->cancelled();
}

// Copies every entry of `from` into the existing directory `to` (see the
// header), then compares both sides.
Copied copyAndCompare(const QString &from, const QString &to, const CancelToken *cancel,
                      const std::function<void(const MoveProgress &)> &onProgress, const std::function<void(QStringView)> &checkpoint,
                      const QString &point)
{
    Copied copied;
    auto listed = install::listTree(from);
    if (!listed) {
        copied.error = listed.error().message;
        return copied;
    }
    std::vector<install::TreeEntry> entries;
    MoveProgress progress;
    progress.stage = MoveProgress::Stage::Copying;
    for (const install::TreeEntry &entry : *listed) {
        if (isLockEntry(entry.path))
            continue;
        if (!entry.stat.directory && !entry.stat.regular && !entry.stat.symlink) {
            copied.error = QStringLiteral("%1/%2 is neither a file, a folder nor a link").arg(from, entry.path);
            return copied;
        }
        if (entry.stat.regular) {
            progress.bytesTotal += qint64(entry.stat.size);
            ++progress.filesTotal;
        }
        entries.push_back(entry);
    }
    if (onProgress)
        onProgress(progress);
    // Directories are made writable for the copy and get their own modes at
    // the end, deepest first, so a read-only folder still receives its files.
    std::vector<std::pair<QString, quint32>> directoryModes;
    for (const install::TreeEntry &entry : entries) {
        if (cancelledNow(cancel)) {
            copied.cancelled = true;
            return copied;
        }
        hit(checkpoint, point);
        const QString source = from + QLatin1Char('/') + entry.path;
        const QString target = to + QLatin1Char('/') + entry.path;
        if (entry.stat.directory) {
            if (::mkdir(native(target).constData(), 0700) != 0 && errno != EEXIST) {
                copied.error = QStringLiteral("cannot create %1: %2").arg(target, systemText(errno));
                return copied;
            }
            directoryModes.emplace_back(target, entry.stat.mode);
        } else if (entry.stat.symlink) {
            QByteArray link(4096, Qt::Uninitialized);
            const ssize_t length = ::readlink(native(source).constData(), link.data(), std::size_t(link.size()));
            if (length < 0 || length >= link.size()) {
                copied.error = QStringLiteral("cannot read the link %1").arg(source);
                return copied;
            }
            link.truncate(length);
            ::unlink(native(target).constData());
            if (::symlink(link.constData(), native(target).constData()) != 0) {
                copied.error = QStringLiteral("cannot make the link %1: %2").arg(target, systemText(errno));
                return copied;
            }
        } else {
            const auto made = install::copyFile(source, target, entry.stat.mode);
            if (!made) {
                copied.error = made.error().message;
                return copied;
            }
            progress.bytesDone += qint64(entry.stat.size);
            ++progress.filesDone;
            copied.bytes += qint64(entry.stat.size);
            ++copied.files;
            if (onProgress)
                onProgress(progress);
        }
    }

    // Compare: sizes, modes and link texts at once, then the bytes of every
    // file on both sides.
    progress.stage = MoveProgress::Stage::Comparing;
    progress.bytesDone = 0;
    progress.filesDone = 0;
    if (onProgress)
        onProgress(progress);
    QStringList sources, targets;
    for (const install::TreeEntry &entry : entries) {
        const QString source = from + QLatin1Char('/') + entry.path;
        const QString target = to + QLatin1Char('/') + entry.path;
        const install::FileStat other = install::statPath(target);
        const bool sameKind = other.directory == entry.stat.directory && other.regular == entry.stat.regular && other.symlink == entry.stat.symlink;
        if (!other.exists || !sameKind || (entry.stat.regular && (other.size != entry.stat.size || other.mode != entry.stat.mode))) {
            copied.error = QStringLiteral("the copy %1 differs from %2").arg(target, source);
            return copied;
        }
        if (entry.stat.symlink && linkText(source) != linkText(target)) {
            copied.error = QStringLiteral("the link %1 differs from %2").arg(target, source);
            return copied;
        }
        if (entry.stat.regular) {
            sources.append(source);
            targets.append(target);
        }
    }
    const auto left = install::md5OfFiles(sources, cancel);
    if (cancelledNow(cancel)) {
        copied.cancelled = true;
        return copied;
    }
    const auto right = install::md5OfFiles(targets, cancel);
    if (cancelledNow(cancel)) {
        copied.cancelled = true;
        return copied;
    }
    if (!left || !right) {
        copied.error = (!left ? left.error() : right.error()).message;
        return copied;
    }
    for (qsizetype i = 0; i < sources.size(); ++i) {
        const auto &a = (*left)[std::size_t(i)];
        const auto &b = (*right)[std::size_t(i)];
        if (!a || !b || toHex(*a) != toHex(*b)) {
            copied.error = QStringLiteral("the copy %1 does not have the bytes of %2").arg(targets.at(i), sources.at(i));
            return copied;
        }
    }
    progress.bytesDone = progress.bytesTotal;
    progress.filesDone = progress.filesTotal;
    if (onProgress)
        onProgress(progress);
    for (auto it = directoryModes.rbegin(); it != directoryModes.rend(); ++it)
        ::chmod(native(it->first).constData(), it->second);
    if (const Status synced = install::syncTree(to); !synced) {
        copied.error = synced.error().message;
        return copied;
    }
    return copied;
}

// Removes every entry of `folder` but the held lock (and the side
// directory holding it), one entry at a time.
QString removeContents(const QString &folder, const std::function<void(QStringView)> &checkpoint, bool keepLock)
{
    const QDir dir(folder);
    for (const QString &name : dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        hit(checkpoint, u"move-removing");
        const QString path = dir.filePath(name);
        if (keepLock && name == sideNameOf()) {
            const QDir side(path);
            for (const QString &inner : side.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
                if (inner != QLatin1String(lockFileName))
                    if (const Status removed = install::removeTree(side.filePath(inner)); !removed)
                        return removed.error().message;
            continue;
        }
        if (const Status removed = install::removeTree(path); !removed)
            return removed.error().message;
    }
    return {};
}

// What remains of the old folder once its contents are gone: the side
// directory goes with the lock's release, the folder itself after it.
void removeEmptied(const QString &folder)
{
    ::rmdir(native(folder + QLatin1Char('/') + sideNameOf()).constData());
    ::rmdir(native(folder).constData());
}

QString editLocked(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit)
{
    return editSettingsLocked(settingsPath, edit);
}

void setFolderKeys(QJsonObject &object, const QString &folder)
{
    object.insert(QStringLiteral("tavernFolder"), folder);
    QJsonObject paths = object.value(QStringLiteral("locations")).toObject();
    for (const char *key : {"gameDirectory", "gameHome", "store"})
        paths.remove(QLatin1String(key));
    if (paths.isEmpty())
        object.remove(QStringLiteral("locations"));
    else
        object.insert(QStringLiteral("locations"), paths);
}

// Brings an earlier store into the folder (resolver.h step 4, kept
// installs): one rename on one file system, else a copy into
// "store.tavern-incoming", renamed to "store" once complete, and then the
// old store removed. Only a directory holding the store's own marker is
// moved or removed.
QString bringStore(const QString &from, const QString &to, const std::function<void(QStringView)> &checkpoint)
{
    const QString incoming = to + QStringLiteral(".tavern-incoming");
    if (const Status removed = install::removeTree(incoming); !removed)
        return removed.error().message;
    const bool fromIsStore = QFileInfo(from + QStringLiteral("/tavern-store.json")).isFile();
    if (!fromIsStore)
        return {};
    if (!identityOf(to).exists) {
        struct stat source{}, parent{};
        const bool sameDevice = ::stat(native(from).constData(), &source) == 0
                             && ::stat(native(QFileInfo(to).absolutePath()).constData(), &parent) == 0 && source.st_dev == parent.st_dev;
        if (sameDevice) {
            if (const Status renamed = install::renameNoReplace(from, to); !renamed)
                return renamed.error().message;
            hit(checkpoint, u"store-moved");
        } else {
            if (::mkdir(native(incoming).constData(), 0700) != 0)
                return QStringLiteral("cannot create %1: %2").arg(incoming, systemText(errno));
            const Copied copied = copyAndCompare(from, incoming, nullptr, {}, checkpoint, QStringLiteral("store-copying"));
            if (!copied.error.isEmpty())
                return copied.error;
            ::chmod(native(incoming).constData(), 0755);
            if (const Status renamed = install::renameNoReplace(incoming, to); !renamed)
                return renamed.error().message;
            hit(checkpoint, u"store-moved");
        }
    }
    if (const Status removed = install::removeTree(from); !removed)
        return removed.error().message;
    // The old cache directory, if the store was all it held.
    ::rmdir(native(QFileInfo(from).absolutePath()).constData());
    return {};
}

Recovery recoverLocked(const QString &settingsPath, const Saved &saved, const std::function<void(QStringView)> &checkpoint)
{
    Recovery recovery;
    if (saved.move) {
        const MoveRecord &record = *saved.move;
        const bool switched = saved.folder == record.to;
        // The lock of whichever side holds the game now; a running move
        // holds it, and then nothing is touched.
        const Identity from = identityOf(record.from);
        const bool fromIsTheFolder = from.exists && from.device == record.fromDevice && from.inode == record.fromInode;
        const QString lockSide = fromIsTheFolder ? record.from : identityOf(record.to).exists ? record.to : QString();
        HeldLock held;
        if (!lockSide.isEmpty()) {
            held = lockFolder(lockSide, QStringLiteral("tavern (recovering a folder move)"));
            if (!held.lock && held.kind != QLatin1String("io")) {
                recovery.moving = true;
                recovery.message = held.error;
                return recovery;
            }
        }
        recovery.acted = true;
        QString finalFolder = saved.folder;
        if (record.method == MoveRecord::Method::Rename) {
            const Identity to = identityOf(record.to);
            if (!switched && !fromIsTheFolder && to.exists && to.device == record.fromDevice && to.inode == record.fromInode) {
                finalFolder = record.to;
                recovery.message = QStringLiteral("the folder was moved to %1 before Tavern stopped; the settings now name it").arg(record.to);
            } else if (!switched && !fromIsTheFolder) {
                recovery.problem = QStringLiteral("neither %1 nor %2 is the folder that was being moved").arg(record.from, record.to);
            } else {
                recovery.message = switched ? QStringLiteral("the move to %1 had ended").arg(record.to)
                                            : QStringLiteral("the move to %1 had not started; nothing changed").arg(record.to);
            }
            held.lock.reset();
            tidyMovedLock(finalFolder == record.to ? record.to : record.from);
        } else if (!switched) {
            // Undone: what was copied goes; the old folder is complete.
            const Identity to = identityOf(record.to);
            if (to.exists && !(to.device == record.fromDevice && to.inode == record.fromInode)) {
                const QString removed = record.createdTarget ? (install::removeTree(record.to).ok() ? QString() : QStringLiteral("cannot remove %1").arg(record.to))
                                                             : removeContents(record.to, {}, false);
                if (!removed.isEmpty())
                    recovery.problem = removed;
            }
            recovery.message = QStringLiteral("the move to %1 was stopped; everything stays in %2").arg(record.to, record.from);
        } else {
            // Finished: the new folder is complete (its marker names this
            // move), the old one goes.
            if (fromIsTheFolder) {
                const QString removed = removeContents(record.from, checkpoint, true);
                if (!removed.isEmpty())
                    recovery.problem = removed;
                held.lock.reset();
                if (removed.isEmpty())
                    removeEmptied(record.from);
            }
            recovery.message = QStringLiteral("the move to %1 is finished").arg(record.to);
        }
        held.lock.reset();
        const QString written = editSettingsFile(settingsPath, [&finalFolder](QJsonObject &object) {
            object.remove(QStringLiteral("folderMove"));
            if (!finalFolder.isEmpty())
                object.insert(QStringLiteral("tavernFolder"), finalFolder);
        });
        if (!written.isEmpty())
            recovery.problem = written;
    }
    if (!saved.storeFrom.isEmpty() && recovery.problem.isEmpty()) {
        const Saved now = readSaved(settingsPath);
        if (!now.folder.isEmpty()) {
            HeldLock held = lockFolder(now.folder, QStringLiteral("tavern (bringing the store in)"));
            if (!held.lock && held.kind != QLatin1String("io")) {
                recovery.moving = true;
                recovery.message = held.error;
                return recovery;
            }
            recovery.acted = true;
            const QString brought = bringStore(now.storeFrom, placesIn(now.folder).store, checkpoint);
            if (!brought.isEmpty())
                recovery.problem = brought;
        }
        const QString written = editSettingsFile(settingsPath, [](QJsonObject &object) { object.remove(QStringLiteral("storeFrom")); });
        if (!written.isEmpty() && recovery.problem.isEmpty())
            recovery.problem = written;
    }
    return recovery;
}

QString kindOfCheck(const FolderCheck &check)
{
    return nameOf(check.refusal != Finding::None ? check.refusal : check.warning);
}

} // namespace

QList<Places> protectedPlacesFor(const Layout &layout)
{
    QList<Places> places;
    if (layout.chosen())
        places.append(layout.places);
    const FoundInstall found = findEarlierInstall();
    if (found.any())
        places.append(found.places);
    return places;
}

Recovery recoverInterrupted(const QString &settingsPath, const std::function<void(QStringView)> &checkpoint)
{
    QString error;
    const auto lock = SettingsLock::take(settingsPath, &error);
    if (!lock) {
        Recovery recovery;
        recovery.problem = error;
        return recovery;
    }
    const Saved saved = readSaved(settingsPath);
    if (!saved.unreadable.isEmpty() || (!saved.move && saved.storeFrom.isEmpty()))
        return {};
    return recoverLocked(settingsPath, saved, checkpoint);
}

ChoiceOutcome chooseFolder(const QString &settingsPath, const QString &folder, bool acceptWarning,
                           const std::function<void(QStringView)> &checkpoint, const CheckContext &checkContext)
{
    ChoiceOutcome outcome;
    const Layout layout = resolve(Overrides{settingsPath, {}, {}, {}, {}, {}});
    if (layout.source == Source::Moving || layout.source == Source::Unreadable) {
        outcome.kind = layout.source == Source::Moving ? QStringLiteral("moving") : QStringLiteral("settings");
        outcome.error = layout.problem;
        return outcome;
    }
    CheckContext context = checkContext;
    context.purpose = CheckContext::Purpose::Choose;
    context.protectedPlaces = protectedPlacesFor(layout);
    // The folder of an earlier install holds that install: only the places
    // of the layout in use are kept out.
    const FolderCheck check = checkFolder(folder, context);
    outcome.folder = check.asked;
    if (layout.source == Source::Folder && !layout.derivedFromOldShape && layout.folder != check.asked) {
        outcome.kind = QStringLiteral("already-chosen");
        outcome.error = QStringLiteral("Tavern already keeps everything in %1; move it with 'tavern folder --move %2' instead")
                            .arg(shownPath(layout.folder), check.asked);
        return outcome;
    }
    if (!check.ok() || (check.warning != Finding::None && !acceptWarning)) {
        outcome.kind = kindOfCheck(check);
        outcome.finding = check.ok() ? check.warning : check.refusal;
        outcome.error = sentenceOf(outcome.finding, shownPath(check.asked), shownPath(check.real));
        return outcome;
    }
    if (!QDir().mkpath(check.asked)) {
        outcome.kind = QStringLiteral("io");
        outcome.error = QStringLiteral("cannot create %1").arg(check.asked);
        return outcome;
    }
    if (!lookInto(check.asked).marker)
        if (const QString marked = writeMarker(check.asked); !marked.isEmpty()) {
            outcome.kind = QStringLiteral("io");
            outcome.error = marked;
            return outcome;
        }
    const FoundInstall found = findEarlierInstall();
    const QString newStore = placesIn(check.asked).store;
    // An earlier install kept where it is: its old store comes into the
    // folder (it only holds metadata between installs, but saves fetching
    // it again).
    QString storeFrom;
    if (layout.derivedFromOldShape && !layout.places.store.isEmpty() && layout.places.store != newStore)
        storeFrom = layout.places.store;
    else if (found.store && found.folder == check.asked && found.places.store != newStore)
        storeFrom = found.places.store;
    outcome.keptEarlier = layout.derivedFromOldShape || (found.any() && found.folder == check.asked);
    {
        QString error;
        const auto lock = SettingsLock::take(settingsPath, &error);
        if (!lock) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = error;
            return outcome;
        }
        const QString written = editSettingsFile(settingsPath, [&](QJsonObject &object) {
            setFolderKeys(object, check.asked);
            if (!storeFrom.isEmpty())
                object.insert(QStringLiteral("storeFrom"), storeFrom);
        });
        if (!written.isEmpty()) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = written;
            return outcome;
        }
    }
    hit(checkpoint, u"folder-chosen");
    if (!storeFrom.isEmpty()) {
        const Recovery brought = recoverInterrupted(settingsPath, checkpoint);
        if (!brought.problem.isEmpty()) {
            // The folder is chosen; only the old store's metadata could not
            // come along, which the next install fetches again.
            outcome.error = brought.problem;
        }
    }
    outcome.ok = true;
    return outcome;
}

MoveOutcome moveFolder(const MoveRequest &request)
{
    MoveOutcome outcome;
    const auto progress = [&request](MoveProgress::Stage stage, qint64 done, qint64 total) {
        if (request.onProgress)
            request.onProgress(MoveProgress{stage, done, total, 0, 0});
    };
    progress(MoveProgress::Stage::Preparing, 0, 0);
    Layout layout = resolve(Overrides{request.settingsPath, {}, {}, {}, {}, {}});
    if (layout.source == Source::Moving || layout.source == Source::Unreadable) {
        outcome.kind = layout.source == Source::Moving ? QStringLiteral("install-running") : QStringLiteral("settings");
        outcome.error = layout.problem;
        return outcome;
    }
    if (layout.source == Source::Custom) {
        outcome.kind = QStringLiteral("custom-locations");
        outcome.error = QStringLiteral("Tavern uses separate places named in %1, not one folder; choose a folder first").arg(layout.settingsPath);
        return outcome;
    }
    if (layout.source != Source::Folder) {
        outcome.kind = QStringLiteral("no-folder");
        outcome.error = notChosenMessage(findEarlierInstall());
        return outcome;
    }
    if (layout.derivedFromOldShape) {
        const ChoiceOutcome kept = chooseFolder(request.settingsPath, layout.folder, true, request.checkpoint, request.checkContext);
        if (!kept.ok) {
            outcome.kind = kept.kind;
            outcome.error = kept.error;
            return outcome;
        }
        layout = resolve(Overrides{request.settingsPath, {}, {}, {}, {}, {}});
    }
    const QString from = layout.folder;
    outcome.from = from;
    if (!identityOf(from).exists) {
        outcome.kind = QStringLiteral("io");
        outcome.error = QStringLiteral("the Tavern folder %1 is not there").arg(from);
        return outcome;
    }
    CheckContext context = request.checkContext;
    context.purpose = CheckContext::Purpose::Move;
    context.currentFolder = from;
    context.protectedPlaces = protectedPlacesFor(layout);
    const FolderCheck check = checkFolder(request.to, context);
    outcome.to = check.asked;
    if (!check.ok()) {
        outcome.kind = nameOf(check.refusal);
        outcome.finding = check.refusal;
        outcome.error = sentenceOf(check.refusal, shownPath(check.asked), shownPath(check.real));
        return outcome;
    }
    HeldLock held = lockFolder(from, request.command);
    if (!held.lock) {
        outcome.kind = held.kind;
        outcome.error = held.error;
        return outcome;
    }
    FolderFlock tokenLock(from);
    const Identity identity = identityOf(from);
    MoveRecord record;
    record.id = newMoveId();
    record.from = from;
    record.to = check.asked;
    record.method = check.sameFileSystem ? MoveRecord::Method::Rename : MoveRecord::Method::Copy;
    record.createdTarget = !check.exists;
    record.fromDevice = identity.device;
    record.fromInode = identity.inode;
    outcome.copied = record.method == MoveRecord::Method::Copy;
    {
        QString error;
        const auto lock = SettingsLock::take(request.settingsPath, &error);
        if (!lock) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = error;
            return outcome;
        }
        const Saved saved = readSaved(request.settingsPath);
        if (saved.folder != from || saved.move) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = QStringLiteral("the settings changed while the move was being prepared; try again");
            return outcome;
        }
        const QString written = editSettingsFile(request.settingsPath, [&record](QJsonObject &object) {
            object.insert(QStringLiteral("folderMove"), record.toJson());
        });
        if (!written.isEmpty()) {
            outcome.kind = QStringLiteral("settings");
            outcome.error = written;
            return outcome;
        }
    }
    hit(request.checkpoint, u"move-recorded");
    const auto finishJournal = [&request](const QString &folder) {
        return editLocked(request.settingsPath, [&folder](QJsonObject &object) {
            object.remove(QStringLiteral("folderMove"));
            if (!folder.isEmpty())
                object.insert(QStringLiteral("tavernFolder"), folder);
        });
    };

    if (record.method == MoveRecord::Method::Rename) {
        if (!QDir().mkpath(QFileInfo(record.to).absolutePath())) {
            finishJournal({});
            outcome.kind = QStringLiteral("io");
            outcome.error = QStringLiteral("cannot create %1").arg(QFileInfo(record.to).absolutePath());
            return outcome;
        }
        // Over an empty folder rename(2) replaces it; else nothing may be
        // there.
        const int renamed = check.exists ? ::rename(native(from).constData(), native(record.to).constData())
                                         : ::renameat2(AT_FDCWD, native(from).constData(), AT_FDCWD, native(record.to).constData(), RENAME_NOREPLACE);
        if (renamed != 0) {
            const QString why = systemText(errno);
            finishJournal({});
            outcome.kind = QStringLiteral("io");
            outcome.error = QStringLiteral("cannot move %1 to %2: %3").arg(from, record.to, why);
            return outcome;
        }
        hit(request.checkpoint, u"move-renamed");
        // The settings name the new place; the journal stays until the
        // lock that came along is tidied, so a kill in between is finished
        // by the next start.
        if (const QString written = editLocked(request.settingsPath, [&record](QJsonObject &object) {
                object.insert(QStringLiteral("tavernFolder"), record.to);
            });
            !written.isEmpty()) {
            // The next start sees the journal and the folder at its new
            // place, and finishes this.
            outcome.kind = QStringLiteral("settings");
            outcome.error = written;
            return outcome;
        }
        hit(request.checkpoint, u"move-switched");
        tokenLock.release();
        held.lock.reset();
        tidyMovedLock(record.to);
        if (const QString written = finishJournal(record.to); !written.isEmpty())
            outcome.error = written;
        hit(request.checkpoint, u"move-done");
        progress(MoveProgress::Stage::Done, 0, 0);
        outcome.ok = true;
        return outcome;
    }

    // Across file systems.
    if (record.createdTarget && !QDir().mkpath(record.to)) {
        finishJournal({});
        outcome.kind = QStringLiteral("io");
        outcome.error = QStringLiteral("cannot create %1").arg(record.to);
        return outcome;
    }
    const auto rollBack = [&] {
        if (record.createdTarget)
            static_cast<void>(install::removeTree(record.to));
        else
            removeContents(record.to, {}, false);
        finishJournal({});
    };
    const Copied copied = copyAndCompare(from, record.to, request.cancel, request.onProgress, request.checkpoint, QStringLiteral("move-copying"));
    if (copied.cancelled || !copied.error.isEmpty()) {
        rollBack();
        outcome.cancelled = copied.cancelled;
        outcome.kind = copied.cancelled ? QStringLiteral("cancelled") : QStringLiteral("io");
        outcome.error = copied.cancelled ? QStringLiteral("cancelled; everything stays in %1").arg(from) : copied.error;
        return outcome;
    }
    outcome.bytes = copied.bytes;
    // The side directory came along only to hold the lock this move took
    // (which is not copied): an empty one is not kept.
    ::rmdir(native(record.to + QLatin1Char('/') + sideNameOf()).constData());
    hit(request.checkpoint, u"move-compared");
    if (const QString marked = writeMarker(record.to, record.id); !marked.isEmpty()) {
        rollBack();
        outcome.kind = QStringLiteral("io");
        outcome.error = marked;
        return outcome;
    }
    ::chmod(native(record.to).constData(), 0755);
    static_cast<void>(install::syncDirectory(record.to));
    hit(request.checkpoint, u"move-marked");
    {
        const QString written = editLocked(request.settingsPath, [&record](QJsonObject &object) {
            object.insert(QStringLiteral("tavernFolder"), record.to);
        });
        if (!written.isEmpty()) {
            rollBack();
            outcome.kind = QStringLiteral("settings");
            outcome.error = written;
            return outcome;
        }
    }
    hit(request.checkpoint, u"move-switched");
    tokenLock.release();
    progress(MoveProgress::Stage::Removing, 0, 0);
    const Identity still = identityOf(from);
    if (still.exists && still.device == record.fromDevice && still.inode == record.fromInode) {
        if (const QString removed = removeContents(from, request.checkpoint, true); !removed.isEmpty()) {
            // The new folder is in use; the next start removes the rest.
            outcome.ok = true;
            outcome.error = removed;
            return outcome;
        }
        held.lock.reset();
        removeEmptied(from);
    }
    held.lock.reset();
    if (const QString written = finishJournal(record.to); !written.isEmpty())
        outcome.error = written;
    hit(request.checkpoint, u"move-done");
    progress(MoveProgress::Stage::Done, 0, 0);
    outcome.ok = true;
    return outcome;
}

} // namespace tavern::locations
