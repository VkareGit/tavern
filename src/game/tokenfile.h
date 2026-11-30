// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The login token: login writes it, logout removes it. Written from the IL of the game's blizzard.bgsclient.dll
// and Assembly-CSharp.dll (DesktopLoginTokenFetcher), and our trials with a
// copy of the game; logout acts only on a game directory and a login Tavern
// saved.
//
// The game (through the CoreFoundation stand-in) reads <game dir>/token
// relative to its working directory, which is the game directory. Where
// the bytes live is tokenplace.h: beside the game directory, with
// <game dir>/token a link to them, so that the installer's swap of trees
// never brings back or loses a login. The file holds encryptToken()'s bytes
// for the GameProfile's user, the same user whose name the game's
// environment carries, mode 0600, replaced atomically (atomicfile.h): a new
// login for account B replaces account A's file in one step, and a failed
// or cancelled login leaves the old file.

#include "gameprofile.h"
#include "gameresult.h"
#include "secret.h"

#include <QString>
#include <QStringView>

namespace tavern::game {

QString tokenFilePath(const QString &gameDirectory);

// Encrypts `token` for profile.user and stores it for the profile's game
// directory (tokenplace.h storeToken: never creates the game directory).
GameStatus writeTokenFile(const GameProfile &profile, const LoginToken &token);

// What a game directory is to logout: only a directory Tavern
// logs in and out of is touched.
enum class GameDirectoryKind : quint8 {
    // Nothing is there.
    Missing,
    // A game directory Tavern installed: it holds the installer's state,
    // .tavern/install.json (src/install/installstate.h; tests/realbackend
    // checks that the two names agree).
    Installed,
    // A directory that holds nothing but the token (or its link): the one
    // the window made for a login before the first install, before
    // tokenplace.h kept the token beside it.
    LoginOnly,
    // Anything else: a mistyped --game-dir, a home directory, a symlink.
    Unrecognised,
};

GameDirectoryKind gameDirectoryKind(const QString &gameDirectory);

// What is stored as the token, for `userName`, in both places tokenplace.h
// knows (the file beside the game directory, and a regular <game>/token
// from before that rule; Tavern's own link is not a token, any other link
// there is Other). One read of at most maxSavedTokenFileBytes each.
enum class TokenFileKind : quint8 {
    Absent,
    // Regular files of this process's user that decrypt for `userName` to
    // a token (isTokenFileFor): a login Tavern saved.
    Tavern,
    // Anything else of that name: a symlink, a directory, another user's
    // file, bytes that are not a token for this user.
    Other,
};

TokenFileKind tokenFileKind(const QString &gameDirectory, QStringView userName);

// Local logout: removes the stored token when it is a login Tavern saved
// for `userName`, for a game directory gameDirectoryKind() recognises (or
// that is not there yet: a login before the first install). Returns whether
// a file was removed: false when there was none, so logging out twice is
// not an error. Anything else is refused as NotTavern and nothing is
// removed: another file of that name, a symlink where the token's file
// should be, a link at <game>/token that is not Tavern's (it may lead to
// another saved login), a directory that is not a game directory. Each file
// checked is the file removed (the same device and inode, through a
// descriptor of its directory), under the token lock that login and the
// installer's adoption take too (tokenplace.h). The result is whether a file
// was in fact removed. The link <game>/token stays; it leads nowhere then.
GameResult<bool> removeTokenFile(const QString &gameDirectory, QStringView userName);

// Whether a token is stored, from lstat alone: nothing is opened or read
// (tokenplace.h tokenStored: a regular file whose size is a non-zero
// multiple of the AES block, beside the game directory or, from before that
// rule, in it).
bool tokenFilePresent(const QString &gameDirectory);

} // namespace tavern::game
