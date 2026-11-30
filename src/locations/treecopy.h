// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Copying a tree to another file system so that what is deleted afterwards
// is decided by what was copied and checked, never by a fresh listing or a
// path, which may meanwhile name something else. Used by the folder move and
// by bringing an earlier store into the folder (foldermove.h).
//
// Every step works through directory handles (src/engine/dirhandle.h):
// below the open root nothing is reached through a symbolic link or across
// a mount point. In four passes:
//
//   scan    the source, before anything is written: every entry with its
//           kind, permission bits, group, size, times, inode and link count
//           (the manifest). A mount point inside the tree, a device, FIFO or
//           socket, or an entry of another user is a refusal: nothing is
//           copied then.
//   copy    each entry into a target directory the caller made (empty, 0700):
//           directories 0700 while they fill, files written from an open
//           descriptor in chunks of 1 MiB (the stop request is looked at
//           between chunks, so one large file does not hold up a cancel),
//           their MD5 taken from the bytes written, links as links, a second
//           name of a file as a hard link again. Then, deepest first, every
//           entry gets the source's group, permission bits, POSIX ACLs and
//           user extended attributes, and its access and modification times
//           (to the nanosecond), so the installer's check by size and time
//           still holds (installer.h).
//   verify  after syncfs(2) of the target: every entry of the copy has the
//           recorded kind, bits, group, ACLs, times and size, every file's
//           bytes are read back and their MD5 is the recorded one, and every
//           source entry is still what was recorded (inode, size, times;
//           a directory's time changes when an entry is added or removed;
//           not the root's own times when only some of its entries were
//           taken, as the person's entries beside them may change). A
//           source that changed while it was copied is a refusal.
//   remove  later, the source entries of the manifest only, deepest first,
//           and each only while it is still what was recorded (kind, inode,
//           size, modification time, and the change time of a file with one
//           name); a directory only when it is empty. Whatever changed or
//           came in since stays and is named.
//
// Names travel as the bytes they are: a name that is not
// valid UTF-8 is scanned, copied, written to the manifest (base64 then) and
// removed by its bytes; messages show it with its odd bytes as \xNN.
//
// Written from the Linux man pages: openat2(2) and the handle rules of
// dirhandle.h, fstatat(2), mkdirat(2), linkat(2), symlinkat(2),
// readlinkat(2), fchown(2), fchmod(2), utimensat(2) and futimens(3)
// (https://man7.org/linux/man-pages/man2/utimensat.2.html: UTIME_OMIT,
// AT_SYMLINK_NOFOLLOW), the xattr calls (flistxattr(2), fgetxattr(2),
// fsetxattr(2); https://man7.org/linux/man-pages/man7/xattr.7.html for the
// "user." and "system.posix_acl_*" names, acl(5) for what the ACL attributes
// hold) and syncfs(2). The passes and the manifest are the project's own
// design.

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

#include "dirhandle.h"

namespace tavern {
class CancelToken;
}

namespace tavern::locations::tree {

// A file system object, by the device and inode fstat(2) gives.
struct Identity {
    quint64 device = 0;
    quint64 inode = 0;
    bool valid() const { return device != 0 || inode != 0; }
    bool operator==(const Identity &) const = default;
};
Identity identityOf(int fd);

// Opens an absolute path as a directory whose last component is not a
// link (the components above it are the user's choice and may be).
fs::Fd openFolder(const QString &path, int *error = nullptr);
// The directory `name` in the open `parent`, not a link and on the same
// mount.
fs::Fd openChild(int parent, const QString &name, int *error = nullptr);

// Whether the open directory `inner` is `outer` or lies below it: its
// ancestors are walked up through "..", by identity, so a bind mount or a
// link does not hide one inside the other. False when the walk
// cannot be made (then the caller refuses on its own).
bool isWithin(int inner, const Identity &outer);

enum class Kind : quint8 { Directory, File, Link };

struct Entry {
    // Relative to the root, with '/', as bytes; "." is the root itself.
    QByteArray path;
    Kind kind = Kind::File;
    quint32 mode = 0;
    quint32 gid = 0;
    quint64 size = 0;
    qint64 atimeNs = 0;
    qint64 mtimeNs = 0;
    qint64 ctimeNs = 0;
    quint64 inode = 0;
    quint64 links = 1;
    // A file: the MD5 (hex) of the bytes copied; a link: its text.
    QByteArray digest;
    // A second name of an earlier file entry (a hard link): its path.
    QByteArray linkOf;
    // The copy has its own entry under this name, written by the caller (the
    // folder's marker naming the move): not copied, not compared, but
    // removed from the source with the rest.
    bool ownCopy = false;
    // The modification time the copy gets, when not the source's: a
    // directory the move's own lock changed (foldermove.cpp).
    qint64 copyMtimeNs = -1;
    // What the copy wrote, once it is complete: the inode and change time
    // of the copy's own entry, so a roll-back removes only what is still
    // exactly that. Zero when not known.
    quint64 copyInode = 0;
    qint64 copyCtimeNs = 0;
};

// A relative path as a person reads it: its bytes as UTF-8, any byte that
// is not shown as \xNN.
QString shownName(const QByteArray &path);

struct Manifest {
    QString id;
    std::vector<Entry> entries;
    qint64 bytes = 0;
    qint64 files = 0;
    // Only some of the root's entries were taken (ScanOptions::keepAtRoot):
    // the root's own times may change with what is left beside them, so the
    // check after the copy does not compare them (not kept in the JSON; the
    // check runs in the move that scanned).
    bool partial = false;
    QByteArray toJson() const;
    static std::optional<Manifest> fromJson(const QByteArray &bytes);
    const Entry *find(const QByteArray &path) const;
};

struct Control {
    const CancelToken *cancel = nullptr;
    // Set from another thread (the window's Cancel, a signal handler).
    const std::atomic<bool> *stop = nullptr;
    // Bytes and files done of the pass running.
    std::function<void(qint64 bytes, qint64 files)> progress;
    std::function<void(QStringView point)> checkpoint;
    // The kill point each copied (or removed) entry visits.
    QString point;
    bool stopped() const;
};

struct Outcome {
    // Empty when it went well.
    QString error;
    // "mount-inside", "special-file", "foreign-owner", "changed", "cancelled"
    // or "io".
    QString kind;
    bool cancelled() const { return kind == QLatin1String("cancelled"); }
    bool ok() const { return error.isEmpty() && kind.isEmpty(); }
};

// The scan. `skip` names relative paths that are neither copied nor
// removed (the move's own lock) and `ownCopy` those the copy has its own of;
// `mtimes` gives the copy another modification time for a path.
struct ScanOptions {
    QStringList skip;
    QStringList ownCopy;
    // A directory whose only entries are skipped is left out as well.
    QStringList dropWhenOnlySkipped;
    QList<std::pair<QString, qint64>> copyMtimes;
    // When set, only the root's entries it accepts are taken; the others are
    // not looked at at all (no stat, no open, nothing below them), neither
    // copied nor removed, and the manifest is partial when any was left out
    // (the folder move: what is not Tavern's stays where it is).
    std::function<bool(const QByteArray &name)> keepAtRoot;
};
Outcome scanTree(int root, const QString &shown, const ScanOptions &options, Manifest &manifest);

// The source's POSIX ACLs and user extended attributes on the target (both
// open), and none the target got on its own (a default ACL of the directory
// it was made in): what the copy pass gives every entry, for a directory a
// caller makes itself. The permission bits are set afterwards, as an ACL
// written here sets the group bits from its mask.
Outcome copyAttributes(int source, int target, const QString &targetShown);

// The copy into `target` (an empty directory the caller made, 0700), and
// the root's own metadata last; then the inode and change time of every
// entry of the copy go into the manifest (Entry::copyInode).
Outcome copyTree(int source, const QString &sourceShown, int target, const QString &targetShown, Manifest &manifest,
                 const Control &control);

// The check after the copy (see above).
Outcome verifyCopy(int source, const QString &sourceShown, int target, const QString &targetShown, const Manifest &manifest,
                   const Control &control);

// The copy placed under its final name, against the manifest, without
// reading any bytes again: every entry there, of its kind, a file of its
// size and modification time, a link with its text. What
// is missing or different, as "missing: PATH" and "changed: PATH"; empty
// when it holds everything the manifest lists.
QStringList checkPlaced(int target, const Manifest &manifest);

struct Removed {
    // Kept because they changed since the copy was checked.
    QStringList changed;
    // Kept because they were not in the manifest (came in later).
    QStringList added;
    // What went wrong (the rest of the source stays).
    QString error;
    // The root holds nothing any more.
    bool empty = false;
    QString describe(const QString &where) const;
};
// The removal of the source's manifest entries (see above); the root itself
// stays for the caller.
Removed removeVerified(int source, const QString &sourceShown, const Manifest &manifest, const Control &control);

// Removes the directory `name` in `parent` with everything in it, only while
// it is `expected` (the staging directory a move made itself); nothing below
// a link or a mount point is touched (dirhandle.h removeAt).
Status removeOwnedDirectory(int parent, const QString &name, const Identity &expected, const QString &shown);

// The entries of the manifest in the directory `name` of `parent` (a copy
// that is not used after all), each only while it is exactly what the copy
// wrote (its inode, size, modification and change time),
// the copy's own marker too; its directories when empty, and then the
// directory itself.
struct CopyRemoval {
    // Nothing of the copy is left under the name (removed now, or not there).
    bool gone = false;
    // Under the name is not the copy this move made: left as it is.
    bool notTheCopy = false;
    // Kept: changed since the copy wrote them, or not the copy's.
    QStringList changed;
    QStringList added;
    // What could not be reached or removed (a disk error, no permission):
    // what is left there is not known to be clean.
    QString error;
    QString describe(const QString &where) const;
};
CopyRemoval removeCopy(int parent, const QString &name, const Identity &expected, const Manifest &manifest, const QString &shown);

} // namespace tavern::locations::tree
