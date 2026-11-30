// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The part of `tavern self-uninstall --remove-game` that removes the game:
// the Tavern folder's own entries (src/locations/places.h isOwnName: the
// game, its home, the store, the saved login, the marker; the person's own
// files in the folder stay), the folder itself when nothing else is left in
// it, and Tavern's settings, state and cache directories.
//
// Nothing is removed while the game runs or an install, a repair or a
// move of the folder is going on: the game directory's lock
// (src/launch/installlock.h) is taken first and held until the folder's
// entries are gone. Every removal goes through directory handles
// (src/engine/dirhandle.h removeAt), so no link or mount point is followed.
//
// Written from no outside source beyond those headers: the layout is the
// project's own (places.h), the directories are the XDG Base Directory
// Specification's (https://specifications.freedesktop.org/basedir-spec/latest/).

#include <QString>
#include <QStringList>
#include <QStringView>

#include <functional>
#include <memory>

namespace tavern::selfinstall {

struct Places;

class GameRemoval {
public:
    // Looks at the Tavern folder the settings name and takes its lock.
    // blocked() says why nothing may be removed now (in English), with
    // blockedKind() "busy" or "io".
    explicit GameRemoval(const Places &places);
    ~GameRemoval();
    GameRemoval(const GameRemoval &) = delete;
    GameRemoval &operator=(const GameRemoval &) = delete;

    QString blocked() const { return m_blocked; }
    QString blockedKind() const { return m_blockedKind; }
    // The Tavern folder, empty when none is chosen.
    QString folder() const { return m_folder; }

    // Removes the folder's own entries (killPoint "self-uninstall-game"
    // before each), releases the lock, removes the folder when it is empty,
    // then the three directories ("self-uninstall-settings" before each).
    // `removed` and `leftAlone` get paths; `notes` sentences. False with
    // `error` set when a removal failed; what was removed stays removed.
    bool run(const std::function<void(QStringView)> &killPoint, QStringList *removed, QStringList *leftAlone, QStringList *notes,
             QString *error);

private:
    struct Lock;
    const Places &m_places;
    QString m_folder;
    QString m_gameDirectory;
    QString m_blocked;
    QString m_blockedKind;
    QString m_keptNote;
    std::unique_ptr<Lock> m_lock;
};

} // namespace tavern::selfinstall
