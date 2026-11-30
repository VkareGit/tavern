// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The file system steps the install transaction is made of, each
// one either complete or not done at all, so the transaction can stop
// between any two of them:
//
//   - a new file appears under its name only complete and flushed: it is
//     written (or copied) to "<name>.tavern-part" in the same directory,
//     fsync'ed and renamed (writeFileAtomically, copyFile);
//   - an unchanged file of the live install enters the staged tree as a
//     hard link (linkFile): no byte is copied, and the live tree is never
//     written through it, because nothing in Tavern writes a file in place;
//   - the staged tree replaces the live one with one renameat2(2)
//     RENAME_EXCHANGE of the two directories (exchangeDirectories).
//
// Measured on a btrfs disk with the 13 GB reference install (5 407 files,
// 106 directories; a Python script timing each step): hard-linking
// the whole tree 78 ms and 2.8 MB of metadata, fsync of every directory
// 0.3 s, RENAME_EXCHANGE 0.3 ms, deleting the replaced tree 64 ms; writing
// 192 MB of changed files as new inodes 0.73 s and +192 MB. A reflink copy of
// the whole tree (btrfs only) took 158 ms and 7.2 MB.
//
// Nothing here follows a symbolic link inside a tree: a link is read as a
// link, copied as a link and removed as a link.

#include <QByteArrayView>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

#include <sys/types.h>

#include "canceltoken.h"
#include "md5.h"
#include "result.h"

namespace tavern::install {

struct FileStat {
    bool exists = false;
    bool regular = false;
    bool directory = false;
    bool symlink = false;
    quint64 size = 0;
    // st_mtim in nanoseconds since the epoch.
    qint64 mtimeNs = 0;
    // Permission bits only.
    quint32 mode = 0;
    quint64 inode = 0;
    quint64 device = 0;
    quint64 links = 0;
};

// lstat(2): a symbolic link is described as itself.
FileStat statPath(const QString &path);

// Creates `path` and its missing parents (0755).
Status makeDirectories(const QString &path);
// Flushes a directory's entries to the disk.
Status syncDirectory(const QString &path);
// One syncfs(2) for the file system holding `path`.
Status syncFileSystem(const QString &path);
// Flushes every directory of a tree, deepest first.
Status syncTree(const QString &root);

// Writes `bytes` to "<path>.tavern-part", sets `mode`, flushes it and renames
// it over `path`, then flushes the directory. A symlink at `path` is
// replaced, never written through.
Status writeFileAtomically(const QString &path, QByteArrayView bytes, mode_t mode);

// A new inode at `to` with the bytes of `from`: a reflink (FICLONE) where the
// file system shares extents (btrfs, xfs), a copy otherwise; flushed and
// renamed into place like writeFileAtomically. The MD5 of the bytes is
// returned when `hash` is set (the copy is then always a real read).
Result<std::optional<Md5>> copyFile(const QString &from, const QString &to, mode_t mode, bool hash = false);

// link(2) `from` to the new name `to` (which must not exist).
Status linkFile(const QString &from, const QString &to);

// rename(2), or with EXDEV a copy and a delete.
Status moveFile(const QString &from, const QString &to, mode_t mode);

// renameat2(RENAME_EXCHANGE): `a` and `b` swap names in one step. Unsupported
// when the file system cannot do it (EINVAL, ENOSYS, EOPNOTSUPP).
Status exchangeDirectories(const QString &a, const QString &b);
// rename(2) that fails if `to` exists (renameat2 RENAME_NOREPLACE).
Status renameNoReplace(const QString &from, const QString &to);

// Deletes a tree without following symbolic links and without crossing
// into another file system; an absent path is fine. `path` is the caller's
// own choice (a directory it named): its parent is opened as given.
Status removeTree(const QString &path);
// Deletes `relative` below the directory `root` names, its parent resolved
// beneath `root` without links or mount points: for a
// path inside a tree someone else may have changed, such as the staged
// tree or the game directory.
Status removeTree(const QString &root, const QString &relative);

// The MD5 of a file's bytes, read in pieces of 1 MiB. `read`, when given,
// grows by each piece's size as it is read (one relaxed atomic add a
// piece), so another thread can watch a large file's progress.
Result<Md5> md5OfFile(const QString &path, const std::atomic<bool> *stop = nullptr, std::atomic<quint64> *read = nullptr);

// Progress of md5OfFiles: files finished (read to the end, or failed) and
// bytes read so far, across all threads.
struct HashProgress {
    qint64 filesDone = 0;
    quint64 bytesDone = 0;
};

// What md5OfFiles reports, and how often. The reports come on the calling
// thread, never on a hashing thread: one as soon as the threads have
// started, then at most one every `intervalMs` (the waiting loop wakes
// every 5 ms, so 0 still means at most about 200 a second), and a last one
// with the final counts when nothing stopped the run. The number of files
// does not change the rate.
struct HashReporting {
    std::function<void(const HashProgress &)> onProgress;
    qint64 intervalMs = 50;
};

// The MD5 of many files on `threads` threads (0: one per core, at most 8),
// while the calling thread keeps its Qt event loop turning, so a Ctrl+C
// (CancelToken) stops it within a moment. A file that cannot be read gets
// nullopt. Cancelled when the token fired.
Result<std::vector<std::optional<Md5>>> md5OfFiles(const QStringList &paths, const CancelToken *cancel, int threads = 0,
                                                   const HashReporting &reporting = {});

// Every entry under `root`, relative, parents before children, without
// following symbolic links: directories, regular files, links and others.
struct TreeEntry {
    QString path;
    FileStat stat;
};
Result<std::vector<TreeEntry>> listTree(const QString &root);

// --- the same steps through a directory handle ---------------------------------
//
// For a tree that is worked on while its name could change: the staged tree
// and the live game directory of an install, each opened once. `relative`
// is resolved beneath `root` (src/engine/dirhandle.h, openBeneath): never
// through a symbolic link, never across a mount point, and never through
// the name the tree had when it was opened, so a tree swapped in under that
// name is neither read nor written. `where` names things in messages.

// lstat below `root`; a path that cannot be reached that way does not exist.
FileStat statBeneath(int root, const QString &relative);
// listTree of the tree open at `root`. A directory that is a mount point
// is listed but not entered.
Result<std::vector<TreeEntry>> listTreeAt(int root, const QString &where);
// syncTree of the tree open at `root` (a mount point inside is not entered).
Status syncTreeAt(int root, const QString &where);
// copyFile from `from` below `fromRoot` to the new name `toName` in the
// directory `toDirectory`: a reflink or a copy under "<name>.tavern-part",
// flushed and renamed into place.
Result<std::optional<Md5>> copyFileAt(int fromRoot, const QString &from, int toDirectory, const QByteArray &toName, mode_t mode,
                                      const QString &fromWhere, const QString &toWhere, bool hash = false);
// md5OfFile of `relative` below `root`.
Result<Md5> md5OfFileAt(int root, const QString &relative, const QString &where);
// md5OfFiles of paths below `root`.
Result<std::vector<std::optional<Md5>>> md5OfFilesAt(int root, const QStringList &relative, const CancelToken *cancel, int threads = 0,
                                                     const HashReporting &reporting = {});

} // namespace tavern::install
