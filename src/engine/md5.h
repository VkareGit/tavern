// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// MD5 keys, the names of almost everything in TACT: content keys, encoding
// keys, config and archive names. Written from the behaviour cards doc-2
// ("Karta: usługa wersji, CDN i pliki konfiguracyjne") and doc-3 ("Karta:
// BLTE, tabela kodowania, manifest instalacji, indeks archiwum"); public
// source: https://wowdev.wiki/TACT#Glossary.
//
// A key is kept as its 16 raw bytes, not as text, so two spellings of the
// same key (upper and lower case hex) compare equal, and the ordering used
// by the encoding table and the archive indexes (unsigned bytes,
// lexicographic) is the array's own operator<=>.

#include <QByteArrayView>
#include <QString>
#include <QStringView>
#include <QtGlobal>

#include <array>
#include <optional>

namespace tavern {

using Md5 = std::array<quint8, 16>;

// The full 16-byte MD5 of `data`.
Md5 md5Of(QByteArrayView data);

// Exactly 32 hex digits, either case; anything else is refused, including
// surrounding spaces, so a key read from a table is either all there or not
// a key.
std::optional<Md5> md5FromHex(QStringView text);

// Lowercase hex, the spelling CDN paths use.
QString toHex(const Md5 &key);

} // namespace tavern
