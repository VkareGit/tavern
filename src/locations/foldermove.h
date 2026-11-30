// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Choosing the Tavern folder, keeping an earlier install where it is, and
// moving the folder later without downloading the game again (task 70).
// Written from no outside source: the journal and its recovery are the
// project's own design, built on rename(2)
// (https://man7.org/linux/man-pages/man2/rename.2.html: one step on one file
// system, EXDEV across two), flock(2)
// (https://man7.org/linux/man-pages/man2/flock.2.html) and fsync(2)
// (https://man7.org/linux/man-pages/man2/fsync.2.html); tests/locations
// kills the move at each of its points.
//
// Moving. Only while the game is not running and nothing installs or
// repairs it: the move holds the game directory's lock
// (src/launch/installlock.h) from before its first step to its end, and an
// exclusive flock(2) on the folder itself (the lock a login and a logout
// take to write or remove the saved login, src/game/tokenplace.h) until the
// old folder is gone or what is left of it is known (third review T13).
// Before any lock it refuses: a settings file inside the folder (it would
// wait on its own lock or move away from under its own path, T14); a
// folder that is not the one chosen (no marker or install state of
// Tavern's, or a marker whose id is not the settings' "tavernFolderId",
// T6); entries in it that are not Tavern's (they are not taken along
// unasked); an installer side directory that is a link or a mount point
// (T4); a target inside the folder by identity, through a bind mount or a
// link too, or a target that is a mount point itself (T18). With the locks
// held it scans the folder through directory handles (treecopy.h) and
// refuses a mount point, a device or another user's entry inside it before
// anything is written. Its journal is the settings file's "folderMove"
// (savedlocations.h), written before the first step, so at every moment
// either the old or the new place is complete and "tavernFolder" names a
// complete one:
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
//                                  and the journal for the next start (T17)
//                                8 remove from the old folder what the
//                                  manifest lists and nothing else, each
//                                  entry only while it is what was copied
//                                  (T3); what changed or came in is kept
//                                  and named in the result
//                                9 journal and manifest removed
//
// The saved login (<folder>/.hearthstone.tavern-token) and the side
// directory move with the game, and the token's link in the game directory
// is relative ("../.hearthstone.tavern-token"), so it points at the moved
// token on either side. Cancel works until step 7 and leaves the old
// folder as it was; the copy looks at a stop request between chunks of
// every file (MoveRequest::stop, T26).
//
// Recovery, at the start of every Tavern (resolver.h), with the settings
// lock and the game directory's lock, acts only on what the journal proves
// is the move's own:
//   - not switched: the old folder must be there (else nothing is touched
//     and the journal stays); the staging directory goes only if its
//     identity is the journal's; a copy already placed under the new name
//     (its identity the staging directory's) goes by its manifest, and an
//     empty folder that was there comes back; method rename: the folder
//     found at the new place by its identity is switched to.
//   - switched: the new folder must open and be the copy (identity and
//     marker) before anything of the old one goes (T1); then step 8.
//   - neither side reachable (a disk not connected): nothing is touched,
//     the journal stays, and the result says so.
// When a running move holds the lock, nothing is touched and the caller is
// told a move is running.
//
// An earlier store brought into the folder (chooseFolder) follows the same
// rule: a rename on one file system, else its own staging directory
// ".store.tavern-incoming-<id>" ("storeMove" in the settings), the store's
// lock held, the old store's entries removed by the manifest; a "store"
// the folder has already is never replaced and the earlier one then stays
// where it is (T5).
//
// Kill points (TAVERN_CRASH_AT=<point>[:<n>], as the installer's;
// tests/locations kills at each one): move-recorded, move-renamed,
// move-staged, move-copying (once per entry), move-compared, move-marked,
// move-placed, move-switched, move-removing (once per entry of the old
// folder), move-done; store-staged, store-copying (once per entry),
// store-moved and store-removing (once per entry) for an earlier store
// being brought in; folder-checked and folder-chosen for a choice.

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
    // name now (third review T10).
    QString expectedFrom;
    // The command named in the lock's record (src/launch/installlock.h).
    QString command = QStringLiteral("tavern folder --move");
    const CancelToken *cancel = nullptr;
    // A stop request set from another thread (the window's Cancel) or a
    // signal handler; looked at between the chunks of every file copied.
    const std::atomic<bool> *stop = nullptr;
    std::function<void(const MoveProgress &)> onProgress;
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
    // "settings-inside", "not-tavern-folder", "foreign-files",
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
};

MoveOutcome moveFolder(const MoveRequest &request);

struct Recovery {
    bool acted = false;
    // A move runs in another Tavern now.
    bool moving = false;
    // What could not be put right, or what was left in the old folder. The
    // journal is kept while no complete folder named by the settings is
    // established (a disk that is not connected), so the next start tries
    // again; otherwise it is dropped.
    QString problem;
    // What was done, for the log.
    QString message;
};

// Finishes or undoes what the settings file's "folderMove" and "storeFrom"
// record. Takes the settings lock.
Recovery recoverInterrupted(const QString &settingsPath, const std::function<void(QStringView)> &checkpoint = {});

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
};

// Makes `folder` the Tavern folder: checks it (a warning is accepted only
// with `acceptWarning`), creates it and its marker, and writes
// "tavernFolder" (removing the old "locations" places, keeping "standIns").
// When it is the folder of an earlier install (findEarlierInstall), that
// install is kept: the old store is moved into it first.
ChoiceOutcome chooseFolder(const QString &settingsPath, const QString &folder, bool acceptWarning,
                           const std::function<void(QStringView)> &checkpoint = {}, const CheckContext &checkContext = {});

// The places a check must keep the new folder out of: those in use (the
// layout) and those of an earlier install.
QList<Places> protectedPlacesFor(const Layout &layout);

} // namespace tavern::locations
