// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Taking the login token out of the address the Battle.net login form
// returns to. Written from a login through the real form, recorded in
// Tavern's web view (the address and the names of the fields it carried,
// never their values).
//
// The form is opened with ref=blizzard-hearthstone://localhost:0/ and
// returns to that address with ?ST=<value>&... added. The token is the whole
// value of the single ST field after URL percent-decoding, a region prefix
// such as "EU-" included. accountId, flow_type and STT are other fields and
// are ignored; nothing of the query except ST's value is kept.
//
// Accepted callback: scheme blizzard-hearthstone (any case), authority
// exactly localhost or localhost:0 (any case), path empty or "/". The
// wtcg:// alias of the game's own name is not confirmed for this install, so it
// is refused like any other address; adding it is one line in
// logincallback.cpp once a recorded callback shows it.
//
// Percent-decoding follows RFC 3986 only: "+" stays "+" (the example
// ST=EU-FICTIONAL%2BONLY gives EU-FICTIONAL+ONLY, and a literal "+" is not
// turned into a space as an HTML form would).

#include "gameresult.h"
#include "secret.h"

#include <QByteArrayView>

namespace tavern::game {

// The largest callback address and token accepted. A real token is a few
// dozen bytes (a 48-byte file was measured); the limits only stop an
// absurd input from being copied around. The token's limit is the one the
// CoreFoundation stand-in reads back: it refuses a token file of
// TAVERN_TOKEN_MAX (4096) bytes or more (stubs/behaviour.toml), and the
// file is the token padded up to the next multiple of 16 (tokencipher.h),
// so 4079 bytes (a 4080-byte file) is the longest token both ends take.
inline constexpr qsizetype maxCallbackLength = 64 * 1024;
inline constexpr std::size_t maxTokenFileBytes = 4096;
inline constexpr std::size_t maxTokenLength = (maxTokenFileBytes - 1) / 16 * 16 - 1;

// The token of a login callback, given as its encoded form (QUrl::toEncoded,
// or the address as the browser reports it). Failures:
//   NotCallback  not blizzard-hearthstone://localhost[:0]/ (the login page,
//                the account-linking page, a foreign host): keep browsing
//   NotFound     no ST field, or ST is empty
//   Ambiguous    ST appears more than once
//   Malformed    a bad percent escape, bytes outside printable ASCII in the
//                address, a value that is not UTF-8 or holds control bytes
//   TooLarge     past maxCallbackLength or maxTokenLength
// No failure message contains any part of the address's query.
GameResult<LoginToken> tokenFromCallback(QByteArrayView encodedUrl);

} // namespace tavern::game
