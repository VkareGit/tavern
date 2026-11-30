// SPDX-License-Identifier: GPL-3.0-or-later
// Removing the game with Tavern (gameremoval.h, which names the sources).
#include "gameremoval.h"

#include "dirhandle.h"
#include "installlock.h"
#include "places.h"
#include "resolver.h"
#include "selfinstall.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <optional>

#include <fcntl.h>
#include <unistd.h>

namespace tavern::selfinstall {

struct GameRemoval::Lock {
    std::optional<launch::InstallLock> held;
};

GameRemoval::GameRemoval(const Places &places) : m_places(places), m_lock(std::make_unique<Lock>())
{
    const locations::Layout layout = locations::resolve({});
    switch (layout.source) {
    case locations::Source::Moving:
        m_blocked = QStringLiteral("another Tavern is moving the Tavern folder; wait until it has finished");
        m_blockedKind = QStringLiteral("busy");
        return;
    case locations::Source::Unreadable:
        m_blocked = QStringLiteral("the settings that name the Tavern folder cannot be read (%1); nothing was removed").arg(layout.problem);
        m_blockedKind = QStringLiteral("io");
        return;
    case locations::Source::Custom:
        // The shape from before the Tavern folder: three places that may lie
        // anywhere, so no folder whose own entries could be told apart.
        m_keptNote = QStringLiteral("The game stays where older settings put it (%1); remove it by hand if you no longer want it.")
                         .arg(layout.places.gameDirectory);
        return;
    case locations::Source::NotChosen:
    case locations::Source::Explicit:
        return;
    case locations::Source::Folder:
        break;
    }
    if (layout.missing || !QFileInfo(layout.folder).isDir()) {
        m_keptNote = QStringLiteral("The Tavern folder %1 is not there; nothing of it was removed.").arg(layout.folder);
        return;
    }
    const locations::FolderContents contents = locations::lookInto(layout.folder);
    if (!contents.evidence()) {
        m_keptNote = QStringLiteral("%1 does not look like a Tavern folder; nothing in it was removed.").arg(layout.folder);
        return;
    }
    m_folder = layout.folder;
    m_gameDirectory = layout.places.gameDirectory;
    // The game's lock: nothing plays, installs or repairs from the folder
    // while its entries go.
    auto lock = launch::InstallLock::acquire(m_gameDirectory, launch::LockPurpose::Install, QStringLiteral("tavern self-uninstall"));
    if (!lock) {
        const launch::LaunchError kind = lock.failure().kind;
        m_blocked = lock.failure().message;
        m_blockedKind = kind == launch::LaunchError::FileError ? QStringLiteral("io") : QStringLiteral("busy");
        m_folder.clear();
        return;
    }
    m_lock->held.emplace(std::move(lock).value());
}

GameRemoval::~GameRemoval() = default;

bool GameRemoval::run(const std::function<void(QStringView)> &killPoint, QStringList *removed, QStringList *leftAlone, QStringList *notes,
                      QString *error)
{
    const auto visit = [&](QStringView point) {
        if (killPoint)
            killPoint(point);
    };
    if (!m_keptNote.isEmpty())
        notes->append(m_keptNote);
    if (!m_folder.isEmpty()) {
        auto folder = fs::openDirectory(m_folder, true);
        if (!folder) {
            *error = folder.error().message;
            return false;
        }
        const auto names = fs::namesIn(folder->get(), m_folder);
        if (!names) {
            *error = names.error().message;
            return false;
        }
        const QString side = QFileInfo(launch::sideDirectoryOf(m_gameDirectory)).fileName();
        for (const QByteArray &name : *names) {
            const QString text = QFile::decodeName(name);
            const QString path = m_folder + u'/' + text;
            if (!locations::isOwnName(text)) {
                leftAlone->append(path);
                continue;
            }
            // The lock's own directory goes after the lock is let go, and
            // the marker last of all: until then a run killed half way and
            // started again still sees a Tavern folder (places.h lookInto).
            if (text == side || text == QLatin1String(locations::markerName))
                continue;
            visit(u"self-uninstall-game");
            if (const auto gone = fs::removeAt(folder->get(), name, path); !gone) {
                *error = gone.error().message;
                return false;
            }
            removed->append(path);
        }
        m_lock->held.reset();
        if (const auto gone = fs::removeAt(folder->get(), QFile::encodeName(side), m_folder + u'/' + side); !gone) {
            *error = gone.error().message;
            return false;
        }
        const QString marker = m_folder + u'/' + QLatin1String(locations::markerName);
        if (QFileInfo::exists(marker)) {
            visit(u"self-uninstall-game");
            if (const auto gone = fs::removeAt(folder->get(), locations::markerName, marker); !gone) {
                *error = gone.error().message;
                return false;
            }
            removed->append(marker);
        }
        [[maybe_unused]] const auto synced = fs::syncHandle(folder->get(), m_folder);
        // The folder itself, when nothing of the person's is in it.
        if (leftAlone->isEmpty() && ::rmdir(QFile::encodeName(m_folder).constData()) == 0)
            removed->append(m_folder);
        else if (!leftAlone->isEmpty())
            notes->append(QStringLiteral("Your own files in %1 stay where they are.").arg(m_folder));
    }
    // Tavern's settings, state and cache, unless the Tavern folder with
    // the person's files in it lies inside one of them.
    for (const QString &base : {m_places.configHome, m_places.stateHome, m_places.cacheHome}) {
        const QString directory = base + QStringLiteral("/tavern");
        if (!QFileInfo(directory).isDir())
            continue;
        if (!m_folder.isEmpty() && QFileInfo::exists(m_folder) && locations::isSameOrBelow(m_folder, directory)) {
            leftAlone->append(directory);
            continue;
        }
        visit(u"self-uninstall-settings");
        auto parent = fs::openDirectory(base, true);
        if (!parent) {
            *error = parent.error().message;
            return false;
        }
        if (const auto gone = fs::removeAt(parent->get(), "tavern", directory); !gone) {
            *error = gone.error().message;
            return false;
        }
        [[maybe_unused]] const auto synced = fs::syncHandle(parent->get(), base);
        removed->append(directory);
    }
    return true;
}

} // namespace tavern::selfinstall
