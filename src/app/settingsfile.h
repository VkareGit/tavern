// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where Tavern keeps things for a real user, and its settings file (task
// 39, task 63). Defaults follow the XDG base directory specification
// (https://specifications.freedesktop.org/basedir-spec/latest/):
//
//   settings file   $XDG_CONFIG_HOME/tavern/settings.json   (~/.config/...)
//   game directory  $XDG_DATA_HOME/tavern/hearthstone       (~/.local/share/...;
//                   the installer's side directory .hearthstone.tavern sits
//                   next to it)
//   game home       $XDG_DATA_HOME/tavern/game-home         (decision 10;
//                   launch::defaultGameHomeRoot)
//   download store  $XDG_CACHE_HOME/tavern/store            (~/.cache/...;
//                   tavern::defaultStoreRoot; holds only metadata between
//                   installs, so it is a cache)
//   stand-ins       stubs/ next to the tavern program (as tavern install)
//
// A variable that is unset or not an absolute path counts as unset, as the
// specification says. Each location can be changed in the settings file's
// "locations" object (not shown in the window) and by an option of
// `tavern open` (--game-dir, --store, --home, --stand-ins, --settings),
// the option winning over the file.
//
// The file, one JSON object:
//
//   {"format": 1, "region": "eu", "gameLocale": "enUS",
//    "updateBeforePlaying": true, "graphicsQuality": "low",
//    "frameRateLimit": 0, "vsync": true, "commandPrefix": "",
//    "environment": "", "closeOnLaunch": false, "illustration": "fireside",
//    "firelight": true, "screenMode": "game", "windowSize": "",
//    "game": {"soundVolume": 40, "streamerMode": 1, ...},
//    "loginPageStyle": true,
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

QString defaultSettingsPath();
// Every field filled with its default.
Locations defaultLocations();
// `over` wins wherever it names a path.
Locations mergedLocations(const Locations &base, const Locations &over);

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
// directory; an empty string, or why it failed, naming the file.
QString writeSettingsFile(const QString &path, const SettingsValues &values, const QJsonObject &raw);

} // namespace tavern::app
