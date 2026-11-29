// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Who and where the game runs as: the user name the game will see and the
// directories it uses. Written from card doc-7 ("Karta: logowanie Battle.net
// i token"), fact 4 (Nazwa użytkownika), card doc-8 ("Karta: uruchomienie
// gry"), F1 and F3, and decision-10 ("Gra dostaje własny katalog domowy").
//
// The token's key is derived from the game's Environment.UserName, which
// under the game's Mono is $USER when that variable exists (even empty),
// otherwise pw_name of getpwuid(getuid()), otherwise "somebody". Tavern
// resolves that name once into a GameUser, sets USER to exactly that value
// in the game's environment (gamehome.h) and derives the key from the same
// object (tokenfile.h). Both take the one GameProfile, so the name the file
// was encrypted for and the name the game decrypts with cannot differ.

#include "gameresult.h"

#include <QByteArray>
#include <QString>

#include <optional>

namespace tavern::game {

class GameUser {
public:
    // Where the name came from, for --json and diagnostics.
    enum class Source : quint8 { UserVariable, PasswdEntry, Fallback };

    const QString &name() const noexcept { return m_name; }
    Source source() const noexcept { return m_source; }

private:
    GameUser(QString name, Source source) : m_name(std::move(name)), m_source(source) {}
    friend GameResult<GameUser> gameUserFrom(const std::optional<QByteArray> &, const std::optional<QByteArray> &);

    QString m_name;
    Source m_source = Source::Fallback;
};

// The name the game's Mono would report, from the raw bytes of $USER (absent
// = nullopt, set but empty = empty) and of the passwd entry's pw_name
// (nullopt when there is no entry). Bytes that are not UTF-8 are refused as
// Unsupported: the card leaves open what Mono makes of them, so a key derived
// from a guess could not be trusted.
GameResult<GameUser> gameUserFrom(const std::optional<QByteArray> &userVariable,
                                  const std::optional<QByteArray> &passwdName);

// The same for this process: its $USER and getpwuid(getuid()).
GameResult<GameUser> currentGameUser();

struct GameProfile {
    // The game's root: Bin/, Data/, Strings/, client.config, token.
    QString gameDirectory;
    // The root of the game's own HOME and XDG directories (decision-10).
    QString homeRoot;
    GameUser user;
};

// Both directories must be absolute; they are kept in clean form (no "..",
// no trailing slash) so the paths in the game's environment are canonical.
GameResult<GameProfile> makeGameProfile(const QString &gameDirectory, const QString &homeRoot, GameUser user);

} // namespace tavern::game
