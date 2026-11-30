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
// exclusive flock(2) on the folder itself until the switch, the lock a
// login and a logout take to write or remove the saved login
// (src/game/tokenplace.h), so a login waits instead of landing in the old
// folder after its token was copied. Its
// journal is the settings file's "folderMove" (savedlocations.h), written
// before the first step, so at every moment either the old or the new
// place is complete and "tavernFolder" names a complete one:
//
//   on one file system           across file systems
//   1 journal (method rename)    1 journal (method copy)
//   2 rename(old, new)           2 copy every entry into the new folder
//                                  (directories, files with their modes,
//                                  links as links; the lock is not copied)
//   3 "tavernFolder" = new       3 compare: every file's size, mode and
//   4 the lock file that came      MD5, every link's text, on both sides
//     along is removed           4 flush the new tree, then its marker
//   5 journal removed              names the move
//                                5 "tavernFolder" = new
//                                6 remove the old folder (only if it is
//                                  still the one the journal names, by
//                                  device and inode)
//                                7 journal removed
//
// The saved login (<folder>/.hearthstone.tavern-token) and the side
// directory move with the game, and the token's link in the game directory
// is relative ("../.hearthstone.tavern-token"), so it points at the moved
// token on either side. Cancel works until step 4 and leaves the old
// folder as it was.
//
// Recovery, at the start of every Tavern (resolver.h), with the settings
// lock and the game directory's lock: a journal whose folder is still the
// old one is undone (method rename: the rename happened, by the inode of
// the new place, and is completed instead; method copy: what was copied is
// removed); a journal whose folder is already the new one is finished
// (method copy: the old folder is removed; method rename: the lock file
// that came along is removed). When a running move holds the
// lock, nothing is touched and the caller is told a move is running.
//
// Kill points (TAVERN_CRASH_AT=<point>[:<n>], as the installer's;
// tests/locations kills at each one): move-recorded, move-renamed,
// move-copying (once per entry), move-compared, move-marked,
// move-switched, move-removing (once per entry of the old folder),
// move-done, and store-copying (once per entry) and store-moved for an
// earlier store being brought in.

#include "foldercheck.h"
#include "resolver.h"

#include <QString>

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
    // The command named in the lock's record (src/launch/installlock.h).
    QString command = QStringLiteral("tavern folder --move");
    const CancelToken *cancel = nullptr;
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
    // "install-running", "no-folder", "custom-locations", "settings", or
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
    // What could not be put right; the journal is dropped anyway, so the
    // next start is not stuck on it.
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
    // An earlier install was kept: its store was brought into the folder.
    bool keptEarlier = false;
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
