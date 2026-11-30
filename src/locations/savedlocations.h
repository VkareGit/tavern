// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The keys of the settings file that say where things are (task 70).
// Written from no outside source: the keys are the project's own design;
// the lock is flock(2) on a directory
// (https://man7.org/linux/man-pages/man2/flock.2.html) and the atomic
// replacement rename(2) (https://man7.org/linux/man-pages/man2/rename.2.html). The
// file belongs to the window's settings (src/app/settingsfile.h); these
// keys belong to this area, and every writer keeps the other one's keys:
//
//   "tavernFolder": "/abs/path"     the chosen Tavern folder (places.h)
//   "locations": {"gameDirectory": ..., "store": ..., "gameHome": ...,
//                 "standIns": ...}  the shape before task 70: three separate
//                                   places, still honoured (resolver.h);
//                                   "standIns" is honoured with a folder too
//   "folderMove": {...}             the journal of a move that has not ended
//                                   (foldermove.h), only while one runs or
//                                   until the next start recovers it
//   "tavernFolderId": "<hex>"       the id the chosen folder's marker
//                                   carries (places.h), so a directory that
//                                   later takes the folder's place is not
//                                   taken for it (third review T6)
//   "storeFrom": "/abs/path"        a store being brought into the folder
//                                   when an earlier install was kept, only
//                                   until that is done
//   "storeMove": {...}              that store's copy while it runs: its
//                                   staging directory and manifest
//                                   (foldermove.h)
//
// Writes go through a lock on the settings file's directory (flock(2) on the
// directory itself, so no extra file is made) and replace the file
// atomically with mode 0600, as the window's own writes do.

#include "places.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

#include <sys/types.h>

namespace tavern::locations {

struct MoveRecord {
    // Rename: the whole folder in one rename(2); Copy: across file systems
    // (treecopy.h); Entries: on one file system, a folder that also holds
    // entries that are not Tavern's, whose own entries are renamed one by
    // one into a staging directory (foldermove.h).
    enum class Method : quint8 { Rename, Copy, Entries };
    QString id;
    QString from;
    QString to;
    Method method = Method::Rename;
    // The target did not exist before the move (an empty folder that was
    // there is put back when the move is undone).
    bool createdTarget = false;
    // The identity of the folder being moved, so a recovery never removes a
    // folder that took the old one's name since.
    quint64 fromDevice = 0;
    quint64 fromInode = 0;
    // A copy: the staging directory beside the target the move made itself
    // (its name, then its identity once made), and the SHA-256 of the
    // manifest file once the copy was checked (foldermove.h).
    QString staging;
    quint64 stagingDevice = 0;
    quint64 stagingInode = 0;
    QString manifest;
    // The identities of the two parents the move writes in: the old
    // folder's (recorded with the journal) and the target's (recorded with
    // the staging directory's name, before it is made). A recovery counts a
    // missing entry as gone only below a parent that is still this very
    // directory, never merely one with the same path (an empty mount point
    // of a disk that is not connected; fourth review F1, F2).
    quint64 fromParentDevice = 0;
    quint64 fromParentInode = 0;
    quint64 toParentDevice = 0;
    quint64 toParentInode = 0;
    // An empty folder that was at the target before the move: its identity,
    // so it is put back as the same directory when the move is undone
    // (fourth review L5).
    quint64 targetDevice = 0;
    quint64 targetInode = 0;
    // Method Entries: the folder's own top-level names that move, in the
    // order they move (the side directory, which holds the move's lock,
    // last). Every method: the names that are not Tavern's and stay in the
    // old folder, for what is said about it.
    QStringList entries;
    QStringList kept;

    QJsonObject toJson() const;
    static std::optional<MoveRecord> fromJson(const QJsonObject &object);
};

// Bringing an earlier store in across file systems (foldermove.h).
struct StoreRecord {
    QString id;
    QString staging;
    quint64 stagingDevice = 0;
    quint64 stagingInode = 0;
    QString manifest;

    QJsonObject toJson() const;
    static std::optional<StoreRecord> fromJson(const QJsonObject &object);
};

struct Saved {
    bool exists = false;
    // Why the file cannot be used: not readable, not a JSON object, or a
    // location key Tavern cannot use. Empty when it can be (or is absent).
    QString unreadable;
    QString folder;
    // The old shape: each field empty where the file names nothing.
    Places custom;
    QString standIns;
    std::optional<MoveRecord> move;
    QString storeFrom;
    std::optional<StoreRecord> storeMove;
    QString folderId;
    bool hasCustom() const { return !custom.gameDirectory.isEmpty() || !custom.gameHome.isEmpty() || !custom.store.isEmpty(); }
};

Saved readSaved(const QString &settingsPath);

// Holds flock(2) on the settings file's directory, creating the directory
// (only that one, 0700) when it is missing.
class SettingsLock {
public:
    static std::optional<SettingsLock> take(const QString &settingsPath, QString *error);
    SettingsLock(SettingsLock &&other) noexcept;
    SettingsLock &operator=(SettingsLock &&) = delete;
    SettingsLock(const SettingsLock &) = delete;
    SettingsLock &operator=(const SettingsLock &) = delete;
    ~SettingsLock();

private:
    SettingsLock() = default;
    int m_fd = -1;
};

// Reads the file, lets `edit` change the object, and writes it back
// atomically (0600). The caller holds the SettingsLock. Refuses (and writes
// nothing) when the file exists but is not a JSON object. An empty string,
// or why it failed, naming the file.
QString editSettingsFile(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit);

// The same, telling apart a write that did not happen (Failed: the file is
// as it was) from one whose new content is in place but whose flush of the
// directory failed (Uncertain: a power loss may still bring the old content
// back; third review T17).
struct SettingsWrite {
    enum class State : quint8 { Written, Failed, Uncertain };
    State state = State::Written;
    QString error;
    bool written() const { return state == State::Written; }
};
SettingsWrite editSettingsChecked(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit);

// fsync(2) of the settings file's directory, once more.
bool syncSettingsDirectory(const QString &settingsPath, QString *error);

// fsync(2) of an open directory (`shown` names it in the error), with the
// same failure the tests can ask for: the step that makes a rename or a
// removal in it last (fourth review F3, L6).
bool syncDirectoryAt(int fd, const QString &shown, QString *error);

// Writes `bytes` to `path` atomically (a part file, fsync, rename, fsync of
// the directory), with the same three outcomes.
SettingsWrite writeFileChecked(const QString &path, const QByteArray &bytes, mode_t mode);

namespace testing {
// For the tests only: this many coming directory flushes of
// writeFileChecked and syncSettingsDirectory fail (EIO), after the rename.
inline int failDirectorySyncs = 0;
} // namespace testing

// The same, taking the lock itself.
QString editSettingsLocked(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit);

// The keys above, as they are in the file now, put over `object` (the
// window's writer keeps them this way, so a folder chosen or moved by
// another Tavern is never written back to an older value).
void carryLocationKeys(const QString &settingsPath, QJsonObject &object);

} // namespace tavern::locations
