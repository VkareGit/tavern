// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Unity's public release API: which package carries the Linux player of a
// given Unity version. Written from behaviour card doc-5 ("Karta:
// odtwarzacz Unity"), fact F2, and decision 7 (take the "Linux Build Support
// (Mono)" module of the macOS editor, 81 MB, instead of the 4.2 GB Linux
// editor); checked against the recorded answer for 6000.3.11f1
// (tests/unity/data/api-6000.3.11f1.json); public source: the API itself,
// https://services.api.unity.com/unity/editor/release/v1/releases?version=6000.3.11f1
//
// The answer is {offset, limit, total, results: [release, ...]}. In the one
// release whose "version" is the one asked for, every download with
// "platform": "MAC_OS" (one per architecture) lists "modules"; the module
// with "id": "linux-mono" is the package: "url", "type" ("PKG"),
// "downloadSize" {"value", "unit": "BYTE"} and "integrity" ("md5-" and the
// base64 MD5 of the file). The Linux editor has no linux-mono module and the
// Windows ones are installers (.exe) this code does not read (doc-5 F6), so
// only MAC_OS counts. When both architectures list the module, they must
// name the same file; two different answers are Ambiguous rather than a
// guess.

#include <QByteArrayView>
#include <QString>
#include <QUrl>
#include <QtGlobal>

#include "md5.h"
#include "result.h"

namespace tavern::unity {

inline constexpr char releaseApiBase[] = "https://services.api.unity.com";

struct PlayerPackage {
    QString version;
    // Unity's short revision ("3000ef702840"), the same value the game's log
    // prints after the version.
    QString revision;
    QUrl url;
    qint64 size = 0;
    Md5 md5{};
};

struct ReleaseParseOptions {
    // The tests serve packages from a local http server; the real API names
    // https URLs only.
    bool allowHttp = false;
    // The real package is 81 319 771 bytes.
    qint64 maxPackageBytes = qint64(512) * 1024 * 1024;
};

// The request path below releaseApiBase for `version` (which must pass
// isUnityVersion; it is percent-encoded anyway).
QString releaseQueryPath(const QString &version);

// The MD5 from an "integrity" value: "md5-" and 24 base64 characters that
// decode to exactly 16 bytes. Any other form (another algorithm, bad
// base64, a wrong length) is refused.
Result<Md5> md5FromIntegrity(QStringView integrity);

// Picks the linux-mono module of the macOS editor for `version` from an API
// answer.
Result<PlayerPackage> parseReleaseResponse(QByteArrayView json, const QString &version,
                                           const ReleaseParseOptions &options = {});

} // namespace tavern::unity
