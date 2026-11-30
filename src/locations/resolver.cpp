// SPDX-License-Identifier: GPL-3.0-or-later
#include "resolver.h"

#include "foldermove.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include "atomicfile.h"

namespace tavern::locations {

namespace {

QString parentOf(const QString &path)
{
    return QFileInfo(path).absolutePath();
}

// The old shape (resolver.h, step 4): the Tavern folder its places make, or
// empty when they are not one folder's.
QString folderOfOldShape(const Places &named, Places *effective, QStringList *foreign)
{
    const Places legacy = legacyPlaces();
    effective->gameDirectory = named.gameDirectory.isEmpty() ? legacy.gameDirectory : named.gameDirectory;
    effective->gameHome = named.gameHome.isEmpty() ? legacy.gameHome : named.gameHome;
    effective->store = named.store.isEmpty() ? legacy.store : named.store;
    if (QFileInfo(effective->gameDirectory).fileName() != QLatin1String(gameDirectoryName))
        return {};
    const QString folder = parentOf(effective->gameDirectory);
    if (folder == QLatin1String("/") || folder == QDir::cleanPath(QDir::homePath()))
        return {};
    const Places inside = placesIn(folder);
    if (effective->gameHome != inside.gameHome)
        return {};
    if (effective->store != inside.store && effective->store != legacy.store)
        return {};
    // Entries that are not Tavern's stay where they are, in a move too
    // (foldermove.h), so they do not keep the folder from being derived.
    // But a folder with something else in it is taken only on positive
    // evidence that it is Tavern's (an installed game, the store or a saved
    // login), as a first choice is (foldercheck.h): the words of an older
    // settings file alone would claim someone else's folder, and the choice
    // that writes the folder into the settings would refuse it on every
    // start.
    const FolderContents contents = lookInto(folder);
    if (!contents.foreign.isEmpty() && !contents.evidence())
        return {};
    *foreign = contents.foreign;
    foreign->sort();
    return folder;
}

void applyExplicit(Places &places, const Overrides &overrides)
{
    if (!overrides.gameDirectory.isEmpty())
        places.gameDirectory = absolutePath(overrides.gameDirectory);
    if (!overrides.gameHome.isEmpty())
        places.gameHome = absolutePath(overrides.gameHome);
    if (!overrides.store.isEmpty())
        places.store = absolutePath(overrides.store);
}

} // namespace

Layout resolve(const Overrides &overrides, quint8 needs)
{
    Layout layout;
    layout.settingsPath = overrides.settingsPath.isEmpty() ? defaultSettingsPath() : absolutePath(overrides.settingsPath);
    layout.standIns = overrides.standIns.isEmpty() ? QString() : absolutePath(overrides.standIns);
    if (!overrides.folder.isEmpty()) {
        layout.source = Source::Folder;
        layout.folder = absolutePath(overrides.folder);
        layout.places = placesIn(layout.folder);
        applyExplicit(layout.places, overrides);
        if (layout.standIns.isEmpty())
            layout.standIns = defaultStandIns();
        return layout;
    }
    quint8 missing = needs;
    if (!overrides.gameDirectory.isEmpty())
        missing &= quint8(~NeedGame);
    if (!overrides.gameHome.isEmpty())
        missing &= quint8(~NeedHome);
    if (!overrides.store.isEmpty())
        missing &= quint8(~NeedStore);
    if (missing == 0) {
        layout.source = Source::Explicit;
        applyExplicit(layout.places, overrides);
        if (layout.standIns.isEmpty())
            layout.standIns = defaultStandIns();
        return layout;
    }

    Saved saved = readSaved(layout.settingsPath);
    if (saved.unreadable.isEmpty() && (saved.move || !saved.storeFrom.isEmpty())) {
        const Recovery recovery = recoverInterrupted(layout.settingsPath);
        if (recovery.moving) {
            layout.source = Source::Moving;
            layout.problem = QStringLiteral("Tavern is moving its folder right now (%1); try again when it is done").arg(recovery.message);
            applyExplicit(layout.places, overrides);
            return layout;
        }
        if (!recovery.problem.isEmpty())
            layout.problem = recovery.problem;
        layout.pendingMove = recovery.pending;
        saved = readSaved(layout.settingsPath);
    }
    if (layout.standIns.isEmpty())
        layout.standIns = saved.standIns.isEmpty() ? defaultStandIns() : saved.standIns;
    if (!saved.unreadable.isEmpty()) {
        layout.source = Source::Unreadable;
        layout.problem = saved.unreadable;
    } else if (!saved.folder.isEmpty()) {
        layout.source = Source::Folder;
        layout.folder = saved.folder;
        layout.places = placesIn(saved.folder);
        // Not there, or another folder in its place:
        // said, with the ways back.
        const FolderPresence presence = presenceOf(saved.folder, saved.folderId);
        if (!presence.present) {
            layout.missing = true;
            layout.missingReason = presence.reason;
            const QString said =
                QStringLiteral("the Tavern folder is missing: %1. If its disk is not connected, connect it. If the folder is at another place "
                               "now, 'tavern folder --set DIR' takes it back from there (only the folder Tavern chose); 'tavern folder --set "
                               "DIR --replace' starts over with another folder (a game that is not in it is downloaded again, and you log in "
                               "again)")
                    .arg(presence.reason);
            layout.problem = layout.problem.isEmpty() ? said : layout.problem + QStringLiteral("; ") + said;
        }
    } else if (saved.hasCustom()) {
        Places effective;
        QStringList foreign;
        const QString folder = folderOfOldShape(saved.custom, &effective, &foreign);
        if (!folder.isEmpty()) {
            layout.source = Source::Folder;
            layout.folder = folder;
            layout.derivedFromOldShape = true;
            layout.foreign = foreign;
            layout.places = effective;
            // Until the store is brought in (chooseFolder), the old one is
            // used where it is.
        } else {
            layout.source = Source::Custom;
            layout.places = effective;
        }
    } else {
        layout.source = Source::NotChosen;
    }
    applyExplicit(layout.places, overrides);
    return layout;
}

FoundInstall findEarlierInstall()
{
    FoundInstall found;
    found.places = legacyPlaces();
    found.folder = parentOf(found.places.gameDirectory);
    const FolderContents folder = lookInto(found.folder);
    found.game = folder.installState || (QFileInfo(found.places.gameDirectory).isDir()
                                         && !QDir(found.places.gameDirectory).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));
    found.token = folder.token;
    found.home = QFileInfo(found.places.gameHome).isDir();
    found.store = QFileInfo(found.places.store + QStringLiteral("/tavern-store.json")).isFile();
    if (folder.installState) {
        auto bytes = game::readSmallFile(found.places.gameDirectory + QStringLiteral("/.tavern/install.json"), 1024 * 1024);
        if (bytes)
            found.version = QJsonDocument::fromJson(bytes.value()).object().value(QStringLiteral("version")).toString();
    }
    return found;
}

QString notChosenMessage(const FoundInstall &found)
{
    QString message = QStringLiteral("Tavern does not know yet where to keep the game. Choose a folder first: run "
                                     "'tavern folder --set DIR', or open the window ('tavern'), or give this command --folder DIR");
    if (found.game || found.token)
        message += QStringLiteral(". An earlier install is in %1; 'tavern folder --set %1' keeps using it where it is").arg(found.folder);
    return message;
}

} // namespace tavern::locations
