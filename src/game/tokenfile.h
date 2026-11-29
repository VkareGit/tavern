#pragma once

// The token file in the game directory: login writes it, logout removes it.
// Written from card doc-7 ("Karta: logowanie Battle.net i token"), facts 3,
// 4 and 7 and check 5.
//
// The game (through the CoreFoundation stand-in) reads <game dir>/token
// relative to its working directory, which is the game directory (doc-8
// F1). The file holds encryptToken()'s bytes for the GameProfile's user, the
// same user whose name the game's environment carries, mode 0600, replaced
// atomically (atomicfile.h): a new login for account B replaces account A's
// file in one step, and a failed or cancelled login leaves the old file.

#include "gameprofile.h"
#include "gameresult.h"
#include "secret.h"

#include <QString>

namespace tavern::game {

QString tokenFilePath(const QString &gameDirectory);

// Encrypts `token` for profile.user and writes it to the profile's game
// directory.
GameStatus writeTokenFile(const GameProfile &profile, const LoginToken &token);

// Local logout: removes the file. Succeeds when there is none, so logging
// out twice is not an error. A symlink at the path is removed, not followed.
GameStatus removeTokenFile(const QString &gameDirectory);

// Whether a token file is there, from lstat alone: the file is not opened
// or read. True for a regular file whose size is a non-zero multiple of the
// AES block (anything else cannot be a token the game would accept).
bool tokenFilePresent(const QString &gameDirectory);

} // namespace tavern::game
