// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The files of one Tavern release that an update needs, where they may come
// from, and how they are proven. Nothing here touches the network or the
// disk; updater.h does the work.
//
// Sources:
//  - A release's files: Tavern-<version>-x86_64.AppImage and SHA256SUMS
//    (bin/release, which uploads them, and the published releases
//    https://github.com/VkareGit/tavern/releases). The latest release's
//    answer lists them under "assets", each with "name", "size" (bytes)
//    and "browser_download_url" ("Get the latest release" and "Release
//    assets" in GitHub's REST API documentation,
//    https://docs.github.com/en/rest/releases/releases#get-the-latest-release,
//    https://docs.github.com/en/rest/releases/assets).
//  - The download address of an asset is <repository>/releases/download/<tag>/<name>
//    (measured on v0.1.1, 2026-12-01: every asset's browser_download_url
//    has that form).
//  - Where a download goes from there, measured with
//    `curl -sIL https://github.com/VkareGit/tavern/releases/download/v0.1.1/Tavern-0.1.1-x86_64.AppImage`
//    (no credentials, 2026-12-01): github.com answers 302 with a Location
//    on https://release-assets.githubusercontent.com/..., which answers 200
//    with the file (Content-Length 158575096, a strong ETag, Accept-Ranges:
//    bytes). The same for SHA256SUMS. So an update asks the API host, the
//    repository's own host, and hosts below githubusercontent.com, over
//    https only, and nothing else.
//  - SHA256SUMS is the output of sha256sum(1): per file one line of 64
//    lowercase hexadecimal digits, two spaces (or a space and '*' in binary
//    mode) and the file name (GNU coreutils manual, "sha256sum invocation",
//    https://www.gnu.org/software/coreutils/manual/html_node/md5sum-invocation.html).
//  - An AppImage of type 2 is an ELF file with the bytes 'A' 'I' 0x02 at
//    offsets 8 to 10 (AppImage specification, "Type 2 image format",
//    https://github.com/AppImage/AppImageSpec/blob/master/draft.md#type-2-image-format).
//
// What the checksum proves: SHA256SUMS comes from the same release as the
// AppImage, so a match shows the file is the one the release holds,
// undamaged and not swapped on the way or in storage. It cannot tell a
// release published by someone else who controls the repository; nothing
// here claims it does.

#include "result.h"
#include "tavernrelease.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

namespace tavern::selfupdate {

// The largest AppImage an update takes: the real one is 158.6 MB (0.1.1),
// so this leaves it room to triple.
inline constexpr qint64 maxImageBytes = qint64(512) * 1024 * 1024;
// SHA256SUMS holds a few lines; 195 bytes for 0.1.1.
inline constexpr qint64 maxSumsBytes = 64 * 1024;
// The latest release's answer with its list of files; the release check's
// own limit (tavernrelease.h).
inline constexpr qint64 maxAnswerBytes = releasecheck::maxAnswerBytes;
inline constexpr char sumsName[] = "SHA256SUMS";

// Where an update's answers and files may come from.
struct Origins {
    releasecheck::ProjectAddress project = releasecheck::builtInProject();
    QUrl apiBase = QUrl(QString::fromLatin1(releasecheck::githubApiBase));
    // Hosts a download may be redirected to besides the repository's own
    // host: these names and any name below them (measured above).
    QStringList storageHosts = {QStringLiteral("githubusercontent.com")};
    // Plain http to this machine (127.0.0.1, ::1, localhost) too, for the
    // tests' local server and the command's testing aids; never anything
    // else over http.
    bool loopbackHttp = false;
};

// https (or loopback http when allowed), no user or password, and a host
// that is the API's, the repository's or one of the storage hosts.
bool addressAllowed(const QUrl &url, const Origins &origins);
// http to 127.0.0.1, ::1 or localhost.
bool isLoopbackHttp(const QUrl &url);

// Tavern-0.1.3-x86_64.AppImage
QString imageName(const releasecheck::ReleaseVersion &version);
// <repository>/releases/download/v0.1.3/ : the base the files are asked
// below, by name.
QUrl downloadBase(const releasecheck::ProjectAddress &project, const releasecheck::ReleaseVersion &version);

struct Asset {
    QString name;
    QUrl url;
    qint64 size = 0;
};

struct ReleaseFiles {
    releasecheck::ReleaseVersion version;
    QUrl page;
    Asset image;
    Asset sums;
};

// The newest release and its two files, from the latest release's answer.
// A release that is not offered (a draft, a pre-release, a tag that is not
// vX.Y.Z) comes back as nothing with `notOffered` saying why. A missing
// file, a size that is not a positive number below the limit, or a
// browser_download_url that is not exactly downloadBase() + name is an
// error: NotFound, TooLarge or Malformed (the address names the field).
struct LatestFiles {
    std::optional<ReleaseFiles> files;
    QString notOffered;
};
Result<LatestFiles> parseLatestFiles(QByteArrayView json, const Origins &origins);

// The 32 bytes of the SHA-256 that `sums` gives for exactly `name`. No
// line for it is NotFound, two lines are Ambiguous, a line that is not
// sha256sum's is skipped unless it names the file (then Malformed).
Result<QByteArray> sumFor(QByteArrayView sums, const QString &name);

// The first bytes of a file are those of a type 2 AppImage.
bool looksLikeAppImage(QByteArrayView head);

} // namespace tavern::selfupdate
