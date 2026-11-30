// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// client.config, the game's connection settings, read from its working
// directory. Written from our trials with a copy of the game (the reference install's
// client.config logged in on eu; without the file the game does not reach
// Battle.net), the keys and hosts named in the game's Assembly-CSharp.dll,
// and the reference install (it is one of the 17 files of the install that
// do not come from Blizzard).
//
// Tavern owns four keys and writes them first, in this order, one per line
// with LF and no other text (the format is Key=Value lines; nothing shows
// the game accepting comments, so the file carries none):
//
//   Aurora.ClientCheck=false
//   Aurora.Env.Override=1
//   Aurora.Env=<region>.actual.battle.net      eu, us or kr
//   Localization.Locale=<locale>
//
// For eu and enUS that is byte for byte reference/game/client.config.
//
// User entries live in client.config itself, after Tavern's four lines: on
// regeneration every line of the existing file is kept, in its order, except
// (a) blank lines and (b) lines whose key, trimmed and compared without
// regard to case, is one of Tavern's four. So a user may add any other key
// the game knows (Aurora.Port, Localization.OverrideBnetLocale, ...) and it
// survives a change of region or language, but a managed key always takes
// the value from Tavern's settings: the region and language are changed in
// Tavern, not by editing the file. A line without "=" is kept as it is. Line
// ends, with any carriage returns just before them, are normalised to LF;
// bytes are otherwise copied unchanged.

#include "gameresult.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <optional>

namespace tavern::game {

enum class Region : quint8 { Eu, Us, Kr };

// "eu", "us", "kr" (lower case, as the version service names regions).
std::optional<Region> regionFromName(QStringView name);
QString nameOf(Region region);
// The game's connection host for the region.
QString hostOf(Region region);

// The locales the game knows (its Assembly-CSharp.dll names these 15).
const QStringList &knownLocales();

// The largest existing client.config read back for merging.
inline constexpr qint64 maxClientConfigSize = 1024 * 1024;

// The new contents from the existing ones (empty when there is no file).
// Unsupported for an unknown locale.
GameResult<QByteArray> clientConfigText(Region region, QStringView locale, QByteArrayView existing);

// Reads <game dir>/client.config if there is one, merges, writes it back
// atomically with mode 0644 (the reference install's mode).
GameStatus writeClientConfig(const QString &gameDirectory, Region region, QStringView locale);

QString clientConfigPath(const QString &gameDirectory);

// What is wrong with the managed entries of an existing client.config, for
// the launch check: each of Tavern's four keys must be
// there exactly once (a key matched as hasKey does: case and spaces aside)
// with the value clientConfigText writes for `region` and `locale`; with no
// region (or an empty locale) any of the three hosts (or a locale the game
// knows) passes. Empty when nothing is wrong; `host` gets the Aurora.Env
// value when there is one. User entries are not looked at.
QString clientConfigProblem(QByteArrayView text, std::optional<Region> region, QStringView locale, QString *host = nullptr);

} // namespace tavern::game
