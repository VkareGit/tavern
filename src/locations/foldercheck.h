// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Whether a folder can be the Tavern folder, checked before
// anything is created there. Written from no outside source: the findings
// and their order are the project's own design; the probe asks the file
// system itself through link(2), symlink(2) and renameat2(2)
// (https://man7.org/linux/man-pages/man2/link.2.html,
// https://man7.org/linux/man-pages/man2/symlink.2.html,
// https://man7.org/linux/man-pages/man2/rename.2.html) and the room through
// statvfs(3) (https://man7.org/linux/man-pages/man3/statvfs.3.html), against
// the measured sizes of space.h. Each finding has a kind the window turns into
// one plain sentence (src/app/qml/FolderCheckPanel.qml) and the command line into
// another; nothing here is shown as it is.
//
// Refused, in this order (the first that applies is the answer):
//   not-absolute     the path does not start at "/"
//   root             "/" itself
//   home             the home directory itself
//   contains-home    a folder that holds the home directory ("/home")
//   through-link     the path leads through a symbolic link to another
//                    place; `real` names that place, which may be chosen
//   inside-game      inside the game directory, its side directory or the
//                    game's home, of the install in use or found
//   inside-store     inside the download store in use or found
//   same-as-current  (a move) the folder Tavern uses now
//   inside-current   (a move) a folder inside the one Tavern uses now
//   contains-current (a move) a folder that holds the one Tavern uses now
//   not-a-directory  a file, or something else that is not a folder
//   foreign          (a choice) a folder that holds anything and shows no
//                    evidence of being a Tavern folder (places.h lookInto:
//                    its marker, an install's state, a store's marker or a
//                    saved login; a directory that merely has one of
//                    Tavern's names is none); an empty folder, a folder not
//                    there yet or a Tavern folder is fine, and other entries
//                    of a Tavern folder are named in `foreign`
//   not-empty        (a move) the target holds anything at all
//   target-is-mount  (a move) the target is an empty folder that is a disk's
//                    own top folder (a mount point): the copy could not be
//                    put in its place, and a disk taken away would leave the
//                    empty mount point under the folder's name
//   not-writable     a probe directory cannot be made in the folder (or,
//                    when the folder is not there yet, in the nearest
//                    folder above it that is)
//   no-hard-links    the probe cannot hard-link a file: the installer links
//                    every unchanged file into the next version's tree
//                    (installer.h step 1; filetree.h linkFile) and cannot
//                    update without it (FAT, exFAT, some network shares)
//   no-symlinks      the probe cannot make a symbolic link: the game reads
//                    its login through the link <game>/token
//                    (src/game/tokenplace.h)
//   no-room          the game itself does not fit (space.h gameBytes); for
//                    a move across file systems, the folder being moved
//
// Warned, the person decides:
//   little-room      the game fits, but not with the store's share and the
//                    Unity package while it downloads (space.h downloadBytes)
//
// A suggestion: when the folder asked for is refused as `home`, `foreign`,
// `not-empty` or `target-is-mount`, a new folder inside it may still do. The
// check then names <asked>/Tavern (or Tavern-2, Tavern-3, ... while that
// name is taken by anything but an empty folder, or, for a choice, a Tavern
// folder), but only after that folder passed the same check itself; no
// suggestion when it does not. A populated folder is never taken as it is.
//
// For a move, the folder in use is looked into as well: its entries that
// are not Tavern's (places.h lookInto) stay where they are (foldermove.h),
// and the room needed across file systems counts Tavern's own entries only,
// without looking below the others.
//
// Not a finding, but measured: whether the file system can exchange two
// directories in one step (renameat2 RENAME_EXCHANGE). The installer uses
// it for the switch to a new version and, without it, falls back to two
// renames that its next run rolls back if it was stopped between them
// (installer.h step 5), so its absence is no reason to refuse a folder.
//
// The probe is a directory ".tavern-probe-<random>" holding a file, a hard
// link to it, a symbolic link and two directories that are exchanged; it is
// removed again before the check answers.
//
// Testing aid: TAVERN_TEST_FREE_BYTES=<n> makes the check count with n free
// bytes on every disk instead of asking statvfs, so the tests of folders
// and moves (which start the tavern command as well) do not depend on the
// room this machine has. A CheckContext's own freeSpace still comes first;
// freeBytesAt always asks the disk.

#include "places.h"

#include <QString>
#include <QStringList>

#include <functional>

namespace tavern::locations {

enum class Finding : quint8 {
    None,
    NotAbsolute,
    Root,
    Home,
    ContainsHome,
    ThroughLink,
    InsideGame,
    InsideStore,
    SameAsCurrent,
    InsideCurrent,
    ContainsCurrent,
    NotADirectory,
    Foreign,
    NotEmpty,
    TargetIsMount,
    NotWritable,
    NoHardLinks,
    NoSymlinks,
    NoRoom,
    LittleRoom,
};

QString nameOf(Finding finding);
// One plain English sentence for the command line, with the paths in it.
QString sentenceOf(Finding finding, const QString &shown, const QString &real);
// What stays where it is, in one sentence: "bliz is not Tavern's and stays
// in ~/games." (up to three names, then "and N more"); `stayed` for after
// the move. Empty for no names.
QString keptSentence(const QStringList &names, const QString &where, bool stayed = false);

// What the probe found where the folder is or will be.
struct ProbeResult {
    Finding refusal = Finding::None;
    QString detail;
    bool exchange = false;
};
ProbeResult probeFileSystem(const QString &where);
qint64 freeBytesAt(const QString &path);

struct CheckContext {
    enum class Purpose : quint8 { Choose, Move };
    Purpose purpose = Purpose::Choose;
    // The folder in use (a move), and the places in use or found, which the
    // new folder may not lie inside.
    QString currentFolder;
    QList<Places> protectedPlaces;
    // The probe and the free space; the tests put in disks this machine
    // does not have (FAT without links, a full disk). Empty: the real ones.
    std::function<ProbeResult(const QString &where)> probe;
    std::function<qint64(const QString &where)> freeSpace;
};

struct FolderCheck {
    QString asked;
    // `asked` with every symbolic link of its existing part resolved.
    QString real;
    Finding refusal = Finding::None;
    Finding warning = Finding::None;
    // The system's words for a failed probe step, for the details.
    QString detail;
    bool exists = false;
    // A Tavern folder already (places.h lookInto), and one with a game.
    bool tavernFolder = false;
    bool holdsGame = false;
    // A Tavern folder's entries that are not Tavern's (left where they are).
    QStringList foreign;
    // A move: the entries of the folder in use that are not Tavern's, which
    // stay where they are (sorted).
    QStringList kept;
    // A new folder inside the one asked for that passed the check (see
    // above); empty when there is none.
    QString suggestion;
    // Free bytes where the folder is or will be; -1 when unknown.
    qint64 freeBytes = -1;
    // What must fit: the game (0 when the folder already holds one, or a
    // move stays on one file system), and the extra while downloading.
    qint64 neededBytes = 0;
    qint64 downloadBytes = 0;
    // A move: the target is on the folder's own file system (one rename).
    bool sameFileSystem = false;
    bool exchangeSupported = false;
    bool ok() const { return refusal == Finding::None; }
};

FolderCheck checkFolder(const QString &path, const CheckContext &context);

// The folder the first run proposes: ~/Games/Tavern (places.h gamesFolder),
// or the first of ~/Games/Tavern-2, Tavern-3, ... that is free, by the same
// rule as the suggestion above, when that name is taken by something that
// is not Tavern's. A Games folder that is a link is proposed where it
// leads. Only names are looked at here; the proposal is then checked as
// any choice is.
QString proposedFolder();

// The bytes of every regular file under `path` (not following links).
qint64 treeBytes(const QString &path);
// The same for Tavern's own entries of a folder only (places.h isOwnName);
// nothing below the other entries is looked at.
qint64 ownBytes(const QString &folder);

} // namespace tavern::locations
