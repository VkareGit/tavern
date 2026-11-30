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
//   "storeFrom": "/abs/path"        a store being brought into the folder
//                                   when an earlier install was kept, only
//                                   until that is done
//
// Writes go through a lock on the settings file's directory (flock(2) on the
// directory itself, so no extra file is made) and replace the file
// atomically with mode 0600, as the window's own writes do.

#include "places.h"

#include <QJsonObject>
#include <QString>

#include <functional>
#include <optional>

namespace tavern::locations {

struct MoveRecord {
    enum class Method : quint8 { Rename, Copy };
    QString id;
    QString from;
    QString to;
    Method method = Method::Rename;
    // The target did not exist before the move (so a rollback removes it
    // whole, not only what the move put into it).
    bool createdTarget = false;
    // The identity of the folder being moved, so a recovery never removes a
    // folder that took the old one's name since.
    quint64 fromDevice = 0;
    quint64 fromInode = 0;

    QJsonObject toJson() const;
    static std::optional<MoveRecord> fromJson(const QJsonObject &object);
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

// The same, taking the lock itself.
QString editSettingsLocked(const QString &settingsPath, const std::function<void(QJsonObject &)> &edit);

// The keys above, as they are in the file now, put over `object` (the
// window's writer keeps them this way, so a folder chosen or moved by
// another Tavern is never written back to an older value).
void carryLocationKeys(const QString &settingsPath, QJsonObject &object);

} // namespace tavern::locations
