// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Tavern's own releases: version numbers, the project's address and the
// answer that names the newest release. Nothing here touches the network
// or the disk; releasewatch.h asks, checkrecord.h remembers.
//
// Sources:
//  - Releases are tags vX.Y.Z with a page <address>/releases/tag/vX.Y.Z
//    (packaging/project.env, which also holds the address).
//  - The newest release: GET https://api.github.com/repos/ACCOUNT/REPO/releases/latest,
//    whose answer is one release object with, among many other fields,
//    "tag_name" (a string), "html_url" (the release's page), "draft" and
//    "prerelease" (booleans); the endpoint never answers with a draft or a
//    pre-release ("Get the latest release" in GitHub's REST API
//    documentation, https://docs.github.com/en/rest/releases/releases#get-the-latest-release).
//    A request without a User-Agent header is refused
//    (https://docs.github.com/en/rest/using-the-rest-api/getting-started-with-the-rest-api#user-agent),
//    and one without a login counts against 60 requests an hour per
//    address (https://docs.github.com/en/rest/using-the-rest-api/rate-limits-for-the-rest-api).
//  - Versions are compared number by number, so 0.10.0 is newer than 0.9.0,
//    and a version with a pre-release part (0.2.0-rc.1) is not a release
//    (Semantic Versioning 2.0.0, items 2, 9 and 11, https://semver.org/).
//
// What an answer may do, whoever wrote it: name a version (only a tag "v"
// and three numbers counts) and, at most, confirm the page Tavern builds
// for that version itself. An "html_url" that is not exactly that page
// under the project's own address is ignored, so no answer can make the
// window's button open another address.

#include "result.h"

#include <QByteArrayView>
#include <QString>
#include <QStringView>
#include <QUrl>
#include <QtGlobal>

#include <compare>
#include <optional>

namespace tavern::releasecheck {

inline constexpr char githubApiBase[] = "https://api.github.com";
// The answer of the latest release is a few kilobytes (the release notes
// and the list of its files make up most of it); more is refused unread.
inline constexpr qint64 maxAnswerBytes = 256 * 1024;

struct ReleaseVersion {
    quint32 major = 0;
    quint32 minor = 0;
    quint32 patch = 0;

    auto operator<=>(const ReleaseVersion &) const = default;
    bool operator==(const ReleaseVersion &) const = default;
    // "0.10.0"
    QString text() const;
    // "v0.10.0"
    QString tag() const;
};

// "X.Y.Z": three numbers of ASCII digits, without leading zeros (but "0"),
// each below one million. Anything else, a pre-release or build part
// among them, is nothing.
std::optional<ReleaseVersion> parseVersion(QStringView text);
// "vX.Y.Z", the same rules after the "v".
std::optional<ReleaseVersion> parseTag(QStringView tag);

// The project's public address, https://HOST/ACCOUNT/REPO.
struct ProjectAddress {
    QUrl page;
    // The GitHub account that holds the repository, and its name.
    QString account;
    QString repository;
};

// The address as packaging/project.env gives it: https, a host, exactly two
// path parts of ASCII letters, digits, '.', '_' and '-' (not "." or ".."),
// and no port, user, query, fragment or trailing slash.
Result<ProjectAddress> parseProjectAddress(const QString &address);
// The address this Tavern was built with (packaging/project.env).
const ProjectAddress &builtInProject();

// <address>/releases/tag/vX.Y.Z
QUrl releasePage(const ProjectAddress &project, const ReleaseVersion &version);
// repos/ACCOUNT/REPO/releases/latest, below githubApiBase.
QString latestReleasePath(const ProjectAddress &project);

struct LatestRelease {
    // The release's version, or nothing when the answer names a release
    // that is not offered (a draft, a pre-release, a tag that is not
    // vX.Y.Z); notOffered then says why, in English.
    std::optional<ReleaseVersion> version;
    QString notOffered;
    // The release's page: always releasePage() of the version.
    QUrl page;
    // Whether the answer's html_url was that page (otherwise it was
    // missing or ignored).
    bool pageConfirmed = false;
};

// Reads the answer of the latest release for `project`. An answer that is
// not a JSON object, or whose tag_name is missing or not a string, is
// Malformed; one larger than maxAnswerBytes is TooLarge.
Result<LatestRelease> parseLatestRelease(QByteArrayView json, const ProjectAddress &project);

} // namespace tavern::releasecheck
