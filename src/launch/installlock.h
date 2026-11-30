// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// One lock per game directory, shared by everything that writes the
// directory or runs the game from it: `tavern install`, the
// repair of `tavern verify`, `tavern launch` and `tavern selftest`. Only one
// of them holds it at a time, so an update or a repair is refused while the
// game runs from the directory, a second install is refused while one runs,
// and a self-test is refused while the game is being played.
//
// Where: <parent>/.<name>.tavern/lock, in the side directory the installer
// keeps next to the game directory (src/install/installer.h), not inside the
// game directory. The installer switches a new tree in by renaming the game
// directory (RENAME_EXCHANGE); a lock inside it would move away with the old
// tree in the middle of the install, and before a first install there is no
// game directory to hold it.
//
// Written from flock(2) (https://man7.org/linux/man-pages/man2/flock.2.html:
// the lock belongs to the open file description and goes away when the
// holder ends) and rename(2)'s RENAME_EXCHANGE
// (https://man7.org/linux/man-pages/man2/rename.2.html); which commands
// share the lock is the project's own design.
//
// How: flock(2) on that file, taken without waiting. The kernel drops a
// flock when the process that holds it ends in any way (SIGKILL, a crash,
// power loss), so a lock is never held by a dead process: a stale lock file
// is simply locked again and rewritten ("taken over"). The file says who
// holds it, as one JSON object, for the messages:
//
//   {"pid": 4242, "purpose": "play", "command": "tavern launch",
//    "since": "2026-11-29T16:20:00Z", "gamePid": 4250, "gameStart": "123456"}
//
// gamePid and gameStart (the process start time from /proc/<pid>/stat, so a
// reused process number is not mistaken for the game) are written once the
// game runs. The game runs in a session of its own and outlives a Tavern
// that is killed, so a lock file whose Tavern is gone but whose game still
// runs keeps the directory locked: the next acquire is refused with
// GameRunning (or SelfTestRunning) until that game ends. A game that ended
// but was never collected by its parent (a zombie, processref.h) has ended.
//
// The descriptor is close-on-exec: the game never inherits it.
//
// The side directory is opened beneath the game directory's parent with
// symbolic links and mount points refused: a link or a
// mount at .<name>.tavern is left as it is and the acquire fails. A new lock
// file is born with its record and already locked (an unnamed file given
// its name only when the name is free, O_TMPFILE and linkat(2)), so a file
// at that name that holds no record (other bytes, whitespace) was not made
// by this Tavern and is never truncated or removed; a
// file of no bytes at all, which an earlier Tavern killed between creating
// and writing it left, holds nothing to lose and is taken over.
//
// Releasing unlinks the file while it is still locked, then closes it, and
// removes the side directory if nothing else is in it; both through the
// handles the lock was taken with, and only while the names still hold the
// file and the directory it locked. A process that opened
// the old file just before the unlink gets a lock on a file that has no name
// any more; acquire checks that the locked file is still the one at the
// path and starts again otherwise.

#include <QString>
#include <QtGlobal>

#include <optional>

#include "launchresult.h"

namespace tavern::launch {

enum class LockPurpose : quint8 {
    // tavern install: a first install or an update.
    Install,
    // tavern verify, which repairs what it finds wrong.
    Repair,
    // tavern launch: the game is being played.
    Play,
    // tavern selftest: the game runs headless for a minute.
    SelfTest,
};

QString nameOf(LockPurpose purpose);

struct LockHolder {
    LockPurpose purpose = LockPurpose::Install;
    qint64 pid = 0;
    QString command;
    // UTC, ISO 8601.
    QString since;
    qint64 gamePid = 0;
    QString gameStart;
};

// The side directory of a game directory, <parent>/.<name>.tavern, and the
// lock file in it. Empty for a path that cannot be a game directory ("/").
QString sideDirectoryOf(const QString &gameDir);
QString lockPathOf(const QString &gameDir);

class InstallLock {
public:
    // Takes the lock or says who holds it: InstallRunning, GameRunning or
    // SelfTestRunning by the holder's purpose (InstallRunning when the
    // holder cannot be read), FileError when the file cannot be made.
    // `command` goes into the file for the messages of others. It makes the
    // side directory and nothing above it: when the game directory's parent
    // is not there it fails (FileError) rather than make it, so a folder
    // moved away meanwhile does not come back empty (a first install makes
    // the parent itself, src/install/installer.h).
    static LaunchResult<InstallLock> acquire(const QString &gameDir, LockPurpose purpose, const QString &command);

    InstallLock(InstallLock &&other) noexcept;
    InstallLock &operator=(InstallLock &&other) noexcept;
    InstallLock(const InstallLock &) = delete;
    InstallLock &operator=(const InstallLock &) = delete;
    ~InstallLock();

    // Records the game's process, so the lock outlives a Tavern that is
    // killed while the game runs (see above).
    LaunchStatus setGameProcess(qint64 pid);

    // The holder of a lock file left by a process that is gone, which this
    // lock replaced; nullopt when the file was new or empty.
    const std::optional<LockHolder> &tookOver() const { return m_tookOver; }
    const LockHolder &holder() const { return m_holder; }
    bool held() const { return m_fd >= 0; }

    void release();

    // For a Tavern that quits while the game it started keeps running (the
    // window's "close Tavern when the game starts"): closes the lock without
    // removing its file, so the record with the game's process keeps the
    // directory locked until that game ends (see above). Does nothing when
    // the lock is not held.
    void leaveForGame();

private:
    InstallLock() = default;
    LaunchStatus writeRecord();
    void closeHandles();

    int m_fd = -1;
    // The game directory's parent and the side directory as the lock was
    // taken through them; the release goes through them.
    int m_parentFd = -1;
    int m_sideFd = -1;
    QString m_path;
    QString m_side;
    QByteArray m_sideName;
    LockHolder m_holder;
    std::optional<LockHolder> m_tookOver;
};

// Who holds the lock of `gameDir` now, without taking it or creating
// anything; nullopt when nobody does (no file, or a stale one).
std::optional<LockHolder> currentLockHolder(const QString &gameDir);

// The refusal acquire gives for `holder`, for callers that probe first.
LaunchFailure lockRefusal(const QString &gameDir, const std::optional<LockHolder> &holder);

} // namespace tavern::launch
