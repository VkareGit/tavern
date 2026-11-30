// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The window's settings file. Where it is and where
// everything else is (the Tavern folder) is the locations area's
// answer (src/locations/resolver.h): the file lives at
// $XDG_CONFIG_HOME/tavern/settings.json unless `tavern open --settings`
// names another, and the keys that say where things are ("tavernFolder",
// the older "locations", and a move's journal) belong to that area; every
// write here keeps them as they are on disk (savedlocations.h).
//
// The file, one JSON object:
//
//   {"format": 1, "region": "eu", "gameLocale": "enUS",
//    "updateBeforePlaying": true, "graphicsQuality": "low",
//    "frameRateLimit": 0, "vsync": true, "commandPrefix": "",
//    "environment": "", "closeOnLaunch": false, "illustration": "fireside",
//    "firelight": true, "screenMode": "game", "windowSize": "",
//    "game": {"soundVolume": 40, "streamerMode": 1, ...},
//    "loginPageStyle": true, "tavernReleaseNotice": true,
//    "tavernFolder": "...",
//    "locations": {"gameDirectory": "...", "store": "...", "gameHome": "...",
//                  "standIns": "..."}}
//
// A missing key takes its default. A key Tavern does not know is kept as
// it is when the file is written again. The file is unreadable (and then
// never overwritten without the user's say, settings.h) when it cannot be
// read, is not a JSON object, has a newer format, or holds a value Tavern
// cannot use (a region that is not offered, a prefix with an open quote,
// a relative location); the reason names the key.

#include "settings.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace tavern::app {

struct Locations {
    QString gameDirectory;
    QString store;
    QString gameHome;
    QString standIns;
};

// $XDG_CONFIG_HOME/tavern/settings.json, as src/locations/places.h says.
QString defaultSettingsPath();

inline constexpr int settingsFormat = 1;
inline constexpr qint64 maxSettingsBytes = 1024 * 1024;

struct SettingsFile {
    SettingsValues values;
    // What the file names; empty fields where it names nothing.
    Locations locations;
    // The whole object as read, so unknown keys survive a rewrite.
    QJsonObject raw;
    bool exists = false;
    // Why the file cannot be used; empty when it can (or does not exist).
    QString unreadable;
};

SettingsFile parseSettings(const QByteArray &bytes, const QStringList &gameLocales, const QString &path);
SettingsFile readSettingsFile(const QString &path, const QStringList &gameLocales);

// The object written for `values`, over `raw` (unknown keys and the
// locations kept).
QJsonObject settingsObject(const SettingsValues &values, const QJsonObject &raw);
// Writes it atomically (src/game/atomicfile.h, mode 0600), creating the
// directory; an empty string, or why it failed, naming the file. The real
// backend writes through writeSettingsObject under the settings lock, with
// the location keys as they are on disk (src/locations/savedlocations.h).
QString writeSettingsFile(const QString &path, const SettingsValues &values, const QJsonObject &raw);
QString writeSettingsObject(const QString &path, const QJsonObject &object);

} // namespace tavern::app
