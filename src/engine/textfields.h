// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Shared pieces of the text formats TACT serves: the patch-service tables
// (BPSV) and the config files. Written from behaviour card doc-2 ("Karta:
// usługa wersji, CDN i pliki konfiguracyjne"), facts 2, 3 and 5; public
// sources: https://cascette-rs.readthedocs.io/en/latest/formats/bpsv.html and
// https://cascette-rs.readthedocs.io/en/latest/formats/config-formats.html.
//
// These are small, strict checks on single fields. They are in one place so
// the table parser and the config parser agree on what a number, a host or a
// path is.

#include <QByteArrayView>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include <limits>
#include <optional>

#include "result.h"

namespace tavern {

// The largest text response the parsers accept. The recorded tables and
// configs are 1.4 to 5.8 KB; the limit is far above any real one and keeps
// a hostile response from making the parser build an unbounded list.
inline constexpr qsizetype maxTextSize = 4 * 1024 * 1024;

// Checks the size limit and decodes UTF-8; invalid UTF-8 is an error, not
// replacement characters, so a corrupted response cannot pass as text.
// `what` names the input in the error message.
Result<QString> decodeText(QByteArrayView data, QLatin1StringView what);

// The lines of `text`, split on LF. A CR right before the LF is dropped, so
// CRLF text reads the same; a CR anywhere else stays part of the line.
QList<QStringView> splitLines(QStringView text);

// A decimal number made only of ASCII digits (no sign, no spaces, no
// leading '+'), at most `max`. Overflow is refused, not wrapped.
std::optional<quint64> parseDecimal(QStringView text, quint64 max = std::numeric_limits<quint64>::max());

// A CDN host name as the cdns table lists it: letters, digits, '.' and '-',
// optionally ":port". Checked because it is pasted into URLs.
bool isValidHost(QStringView host);

// A CDN path such as "tpr/hs": segments of letters, digits, '.', '_' and '-'
// separated by single '/', no empty, "." or ".." segment, no leading or
// trailing '/'. Checked because it is pasted into URLs.
bool isValidCdnPath(QStringView path);

} // namespace tavern
