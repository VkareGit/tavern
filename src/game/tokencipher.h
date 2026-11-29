// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The bytes of <game dir>/token. Written from card doc-7 ("Karta: logowanie
// Battle.net i token"), fact 4, which read them from the IL of
// blizzard.bgsclient.dll (Registry..cctor, RegistryDarwin.GetEncryptionKey,
// GetEncryptionIV, .ctor, Encryption.EncryptStringToBytes):
//
//   password = s_entropy (16 bytes) with byte i XORed with the low byte of
//              UTF-16 unit i of the user name, for i < min(16, length)
//   key      = PBKDF2-HMAC-SHA1(password, ASCII "someSalt", 1000, 16 bytes)
//   file     = AES-128-CBC(key, IV = 16 zero bytes, PKCS#7) of the token's
//              UTF-8 bytes: no IV, header, BOM, encoding or newline added
//
// tools/token_vector.py is an independent implementation of the same; the
// tests reproduce every vector it prints (tests/game/token-vectors.json).
// AES and PBKDF2 come from OpenSSL's libcrypto.

#include "gameresult.h"
#include "secret.h"

#include <QStringView>

#include <array>
#include <span>

namespace tavern::game {

inline constexpr std::size_t tokenKeySize = 16;
inline constexpr int tokenKeyIterations = 1000;

// What a saved login may be, for telling one from any other file: the
// limits an earlier version wrote with (up to 4096 bytes of token, so a
// file of up to 4112 bytes), above the ones a new login keeps to
// (logincallback.h maxTokenLength, for the stand-in), so logout can still
// recognise and remove such a file (second review R23).
inline constexpr std::size_t maxSavedTokenLength = 4096;
inline constexpr std::size_t maxSavedTokenFileBytes = (maxSavedTokenLength / 16 + 1) * 16;

// The PBKDF2 password for `userName`. Not a secret by itself (it follows
// from the user name and a public constant), but kept in a SecretBytes like
// the key so no copy of either outlives its use.
SecretBytes tokenPassword(QStringView userName);

// The AES key for `userName`.
GameResult<SecretBytes> tokenKey(QStringView userName);

// The exact contents of <game dir>/token for this token and user name.
GameResult<SecretBytes> encryptToken(const LoginToken &token, QStringView userName);

// Whether `file` is what encryptToken() makes for `userName` and some token:
// it decrypts with that user's key to valid PKCS#7 padding, and the text is
// one tokenFromCallback (logincallback.h) could have given, 1 to
// maxSavedTokenLength bytes of UTF-8 without control bytes (the earlier
// limit: a login saved under it is still a login). What logout uses to
// tell a saved login from any other file of that name (DRAFT-41). The plain
// text is wiped and never returned.
bool isTokenFileFor(std::span<const unsigned char> file, QStringView userName);

} // namespace tavern::game
