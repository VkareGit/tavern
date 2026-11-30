// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Key=Value line files the game reads: client.config (clientconfig.h)
// and its options.txt (gameoptions.h). Both are edited by keeping the user's lines
// and changing only named keys, so both need the same splitting and the
// same notion of a line's key.

#include <QByteArray>
#include <QByteArrayList>
#include <QByteArrayView>

#include <optional>

namespace tavern::game {

// The lines of `text` without their LF or CRLF ends; no empty last entry
// for a file that ends with a line end.
QByteArrayList splitLines(QByteArrayView text);

// The key of a Key=Value line, trimmed; nullopt for a line without "=".
std::optional<QByteArrayView> keyOf(QByteArrayView line);

// Whether the line's key is `key`, ignoring ASCII case and surrounding
// spaces. Case is ignored because nothing says whether the game's readers
// are case-sensitive, and treating "aurora.env" as Aurora.Env is the side
// that never lets a stray spelling override or duplicate a managed key.
bool hasKey(QByteArrayView line, QByteArrayView key);

} // namespace tavern::game
