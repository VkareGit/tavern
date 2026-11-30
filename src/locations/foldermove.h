// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Choosing the Tavern folder, keeping an earlier install where it is, and
// moving the folder later without downloading the game again.
// Written from no outside source: the journal and its recovery are the
// project's own design, built on rename(2)
// (https://man7.org/linux/man-pages/man2/rename.2.html: one step on one file
// system, EXDEV across two), flock(2)
// (https://man7.org/linux/man-pages/man2/flock.2.html) and fsync(2)
// (https://man7.org/linux/man-pages/man2/fsync.2.html); tests/locations
// kills the move at each of its points.
//
// Moving. Tavern's own entries move (places.h isOwnName: the game
// directory, the installer's side directory, the saved login, the game's
// home, the store, the marker); everything else in the folder is the
// person's and stays where it is: it is named before the move and
// in its result, and it is never opened, renamed or looked below (the scan
// does not even stat it). The old folder then stays too, without its marker.
//
// Only while the game is not running and nothing installs or
// repairs it: the move holds the game directory's lock
// (src/launch/installlock.h) from before its first step to its end, and an
// exclusive flock(2) on the folder itself (the lock a login and a logout
// take to write or remove the saved login, src/game/tokenplace.h) until the
// old folder is gone or what is left of it is known.
// Before any lock it refuses: a settings file inside the folder (it would
// wait on its own lock or move away from under its own path); a
// folder that is not the one chosen (no marker or install state of
// Tavern's, or a marker whose id is not the settings' "tavernFolderId");
// an installer side directory that is a link or a mount point; a target inside the folder by identity, through a bind mount or a
// link too, or a target that is a mount point itself. With the locks
// held it scans the folder through directory handles (treecopy.h) and
// refuses a mount point, a device or another user's entry inside its own
// entries before anything is written. Its journal is the settings file's
// "folderMove" (savedlocations.h), written before the first step, so at
// every moment either the old or the new place is complete and
// "tavernFolder" names a complete one. One of three methods: a folder that
// holds only Tavern's own entries is renamed whole on one file system and
// copied across two; one that also holds the person's entries is copied the
// same way across two (only its own entries, see below), and on one file
// system has its own entries gathered:
//
//   on one file system           across file systems
//   1 journal (method rename)    1 journal (method copy) with the name of
//   2 rename(old, new)             the staging directory
//   3 "tavernFolder" = new       2 the staging directory ".<new
//   4 the lock file that came      name>.tavern-move-<id>" beside the new
//     along is removed             place, made with mkdir(2) (failing if
//   5 journal removed              anything is there), 0700; its identity
//                                  into the journal; its marker names the
//                                  move
//                                3 copy every entry into it with its
//                                  permissions, group, ACLs and times
//                                  (treecopy.h); the lock is not copied
//                                4 sync, read every file back: bytes,
//                                  metadata, and the old folder unchanged
//                                  since its scan
//                                5 the manifest (what was copied and
//                                  checked) beside the settings file, its
//                                  SHA-256 into the journal
//                                6 rename the staging directory to the
//                                  new name (over an empty folder only
//                                  while it is still empty)
//                                7 "tavernFolder" = new; a write that did
//                                  not happen undoes 6 and 2, one whose
//                                  flush is uncertain keeps the old folder
//                                  and the journal for the next start
//                                8 remove from the old folder what the
//                                  manifest lists and nothing else, each
//                                  entry only while it is what was copied;
//                                  what changed or came in is kept
//                                  and named in the result
//                                9 journal and manifest removed
//
//   on one file system, with the person's entries (method entries)
//   1 journal (method entries) with the own entries in the order they
//     move, the side directory last (it holds the move's lock, so every
//     other Tavern finds it held where it looks while the game moves), the
//     entries that stay, and the staging directory's name
//   2 the staging directory ".<new name>.tavern-move-<id>" beside the new
//     place, as a copy's (mkdir(2), 0700, its identity and its parent's
//     into the journal, the parent flushed)
//   3 each own entry renamed into it (renameat2(2) RENAME_NOREPLACE), both
//     directories flushed after each; an entry gone meanwhile is skipped
//   4 the staging directory gets the old folder's permission bits, group
//     and times, and is flushed
//   5 renamed to the new name (over an empty folder by an exchange, as a
//     copy is), the parent flushed
//   6 "tavernFolder" = new (as step 7 of a copy)
//   7 the lock that came along is tidied, an empty folder kept under the
//     staging name goes, and the old folder goes only if nothing is left
//     in it
//   8 journal removed
//
// Across file systems with the person's entries, the scan takes only the
// own entries (treecopy.h ScanOptions::keepAtRoot), so only they are copied,
// checked and later removed, and the check that the old folder did not
// change while it was copied looks only at them (not at the root's own
// times, which the person's entries beside them may change). The old folder
// is not empty afterwards and stays.
//
// The saved login (<folder>/.hearthstone.tavern-token) and the side
// directory move with the game, and the token's link in the game directory
// is relative ("../.hearthstone.tavern-token"), so it points at the moved
// token on either side. Cancel works until the switch and leaves the old
// folder as it was (method entries: every entry renamed back, the old
// folder's times put back); the copy looks at a stop request between chunks
// of every file (MoveRequest::stop), the gathering between entries.
//
// Durability: every rename the move or the store
// adoption makes is flushed in both parents (fsync(2) of each directory)
// before the settings say anything about it, and a directory the move had
// to create is flushed in its own parent; the switch is flushed (the
// settings' directory) before the journal goes. A flush that fails keeps
// the journal, and the next start finishes the step.
//
// Over an empty folder that was there before, the copy is placed with
// renameat2(RENAME_EXCHANGE): the empty folder then waits under the staging
// name, and is put back as the same directory (inode, permissions, ACL)
// when the move is undone, or removed once the switch is made.
//
// The one rule of recovery and of every roll-back:
// the record of a move is dropped only when every place the move wrote to
// has been reached and is proven clean (nothing of the move's own left, or
// what is left is named as no longer the move's: changed or added by
// someone) or proven complete. A side that cannot be reached (its parent
// missing, an empty mount point in its place, any error but a proven
// absence inside the very parent the journal recorded) keeps the journal
// and the manifest, changes nothing there, and every start says what waits
// and where (Recovery::pending; `tavern folder`, every command's note, the
// window). When it comes back, the next start finishes by itself.
// `tavern folder --forget-move` (forgetMove) drops such a record after
// saying what stays where.
//
// Recovery, at the start of every Tavern (resolver.h), with the settings
// lock and the game directory's lock, acts only on what the journal proves
// is the move's own:
//   - not switched: the old folder must be there (else nothing is touched
//     and the journal stays); the target's parent must be the one the
//     journal recorded; the staging directory goes only if its identity is
//     the journal's; a copy already placed under the new name (its identity
//     the staging directory's) goes by its manifest, each entry only while
//     it is what the copy wrote, and an empty folder that was there
//     comes back as itself; method rename: the folder found at the new
//     place by its identity is switched to (its parents flushed first), and
//     one found at the old place while the settings name the new is
//     switched back (a rename a power cut took back); method entries: only
//     while the old folder's flock is free (a running move holds it until
//     its switch), with the lock where the side directory is now, every
//     own entry is renamed back from the staging directory or the folder
//     placed under the new name, which then goes if nothing else came in.
//   - switched, method entries: the folder at the new place must be the
//     staging directory by identity; an own entry still in the old folder
//     joins it, and then step 7.
//   - switched: the new folder must open, be the copy (identity and
//     marker) and hold every entry of the manifest by kind, size and time
//     before anything of the old one goes; the old folder must be
//     there, or proven gone inside its recorded parent; then step 8.
// When a running move holds the lock, nothing is touched and the caller is
// told a move is running.
//
// An earlier store brought into the folder (chooseFolder) follows the same
// rule: a rename on one file system, else its own staging directory
// ".store.tavern-incoming-<id>" ("storeMove" in the settings), the store's
// lock held, the old store's entries removed by the manifest; a "store"
// the folder has already is never replaced and the earlier one then stays
// where it is.
//
// Kill points (TAVERN_CRASH_AT=<point>[:<n>], as the installer's;
// tests/locations kills at each one): move-recorded, move-renamed,
// move-rename-synced, move-staged, move-gathering (once per entry moved),
// move-gathered, move-copying (once per entry),
// move-compared, move-marked, move-placed, move-switched, move-removing
// (once per entry of the old folder), move-done; store-staged,
// store-copying (once per entry), store-renamed, store-moved and
// store-removing (once per entry) for an earlier store being brought in;
// folder-checked and folder-chosen for a choice.

#include "foldercheck.h"
#include "resolver.h"

#include <QString>

#include <atomic>
#include <functional>

namespace tavern {
class CancelToken;
}

namespace tavern::locations {

struct MoveProgress {
    enum class Stage : quint8 { Preparing, Copying, Comparing, Removing, Done };
    Stage stage = Stage::Preparing;
    qint64 bytesDone = 0;
    qint64 bytesTotal = 0;
    qint64 filesDone = 0;
    qint64 filesTotal = 0;
};

struct MoveRequest {
    QString settingsPath;
    QString to;
    // The folder the caller showed and the person confirmed: when set, the
    // move is refused ("folder-changed") unless it is the one the settings
    // name now.
    QString expectedFrom;
    // The command named in the lock's record (src/launch/installlock.h).
    QString command = QStringLiteral("tavern folder --move");
    const CancelToken *cancel = nullptr;
    // A stop request set from another thread (the window's Cancel) or a
    // signal handler; looked at between the chunks of every file copied.
    const std::atomic<bool> *stop = nullptr;
    std::function<void(const MoveProgress &)> onProgress;
    // Called once, before the first step, with the folder and its entries
    // that are not Tavern's and stay where they are (sorted; often none).
    std::function<void(const QString &from, const QStringList &kept)> onKept;
    // Called at each kill point; the command line kills itself here when
    // TAVERN_CRASH_AT names the point.
    std::function<void(QStringView point)> checkpoint;
    // For the tests: the probe and free space the check uses.
    CheckContext checkContext;
};

struct MoveOutcome {
    bool ok = false;
    bool cancelled = false;
    // A finding of the check (foldercheck.h nameOf), "game-running",
    // "install-running", "no-folder", "custom-locations", "settings",
    // "settings-inside", "not-tavern-folder",
    // "unsafe-side", "mount-inside", "target-is-mount", "special-file",
    // "foreign-owner", "changed", "folder-changed", "unfinished-move" or
    // "io".
    QString kind;
    Finding finding = Finding::None;
    QString error;
    QString from;
    QString to;
    bool copied = false;
    qint64 bytes = 0;
    // The entries that are not Tavern's and stayed in the old folder.
    QStringList kept;
    // A target refused as it is but whose new subfolder would do
    // (foldercheck.h): that subfolder.
    QString suggestion;
};

MoveOutcome moveFolder(const MoveRequest &request);

namespace testing {
// For the tests only: giving the moved folder the old one's group fails
// as for a group this user is not in (EPERM).
inline bool failGroupChange = false;
} // namespace testing

struct Recovery {
    bool acted = false;
    // A move runs in another Tavern now.
    bool moving = false;
    // What could not be put right, or what was left in the old folder, in a
    // sentence for the person.
    QString problem;
    // The journal is kept: what waits, and where (the rule above).
    std::optional<PendingMove> pending;
    // What was done, for the log.
    QString message;
};

// Finishes or undoes what the settings file's "folderMove" and "storeFrom"
// record. Takes the settings lock.
Recovery recoverInterrupted(const QString &settingsPath, const std::function<void(QStringView)> &checkpoint = {});

// Drops the record of a move that waits (Recovery::pending) after one more
// try to finish it, touching nothing on any disk: what it would have
// cleaned up stays where it is, as `leftBehind` says.
struct ForgetOutcome {
    bool ok = false;
    // A record was dropped (false: there was none, or it was finished now).
    bool forgotten = false;
    QString leftBehind;
    QString kind;
    QString error;
    // What the try before it did.
    QString message;
};
ForgetOutcome forgetMove(const QString &settingsPath);

// Whether `folder` is there and is the folder with `folderId` (when
// given), by its marker read without following a link; why not, in words.
struct FolderPresence {
    bool present = false;
    QString reason;
};
FolderPresence presenceOf(const QString &folder, const QString &folderId);

struct ChoiceOutcome {
    bool ok = false;
    QString kind;
    Finding finding = Finding::None;
    QString error;
    QString folder;
    // An earlier install was kept: the places chosen hold it.
    bool keptEarlier = false;
    // Entries of the folder that are not Tavern's; they stay where they are.
    QStringList foreign;
    // A folder refused as it is but whose new subfolder would do
    // (foldercheck.h): that subfolder.
    QString suggestion;
    // A choice refused by the folder's check: that check whole (its real
    // place and sizes, for a window that says it as it says any check).
    FolderCheck check;
};

// Makes `folder` the Tavern folder: checks it (a warning is accepted only
// with `acceptWarning`), creates it and its marker, and writes
// "tavernFolder" (removing the old "locations" places, keeping "standIns").
// When it is the folder of an earlier install (findEarlierInstall), that
// install is kept: the old store is moved into it first.
//
// While a folder is chosen and there, choosing another is refused
// ("already-chosen": move it instead). While the chosen one is missing
// (resolver.h Layout::missing), `folder` is taken back
// only when its marker carries the settings' "tavernFolderId" (the folder
// found at another place); anything else is refused
// ("not-the-missing-folder") unless `replace` says to start over with it,
// which then works as a first choice. `replace` while the chosen folder is
// there is refused as "already-chosen".
ChoiceOutcome chooseFolder(const QString &settingsPath, const QString &folder, bool acceptWarning,
                           const std::function<void(QStringView)> &checkpoint = {}, const CheckContext &checkContext = {},
                           bool replace = false);

// The places a check must keep the new folder out of: those in use (the
// layout) and those of an earlier install.
QList<Places> protectedPlacesFor(const Layout &layout);

} // namespace tavern::locations
