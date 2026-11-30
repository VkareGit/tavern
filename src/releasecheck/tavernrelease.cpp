// SPDX-License-Identifier: GPL-3.0-or-later
// Tavern's releases and the latest release's answer (tavernrelease.h, which
// names the sources).
#include "tavernrelease.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>

namespace tavern::releasecheck {

namespace {

constexpr quint32 numberLimit = 1'000'000;

std::optional<quint32> number(QStringView part)
{
    if (part.isEmpty() || part.size() > 6 || (part.size() > 1 && part.front() == u'0'))
        return std::nullopt;
    quint32 value = 0;
    for (const QChar c : part) {
        if (c < u'0' || c > u'9')
            return std::nullopt;
        value = value * 10 + quint32(c.unicode() - u'0');
    }
    if (value >= numberLimit)
        return std::nullopt;
    return value;
}

bool nameOk(const QString &name)
{
    if (name.isEmpty() || name.size() > 100 || name == u"." || name == u"..")
        return false;
    for (const QChar c : name) {
        const bool ok = (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') || c == u'.' || c == u'_'
                     || c == u'-';
        if (!ok)
            return false;
    }
    return true;
}

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("latest release: ") + message);
}

} // namespace

QString ReleaseVersion::text() const
{
    return QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
}

QString ReleaseVersion::tag() const
{
    return u'v' + text();
}

std::optional<ReleaseVersion> parseVersion(QStringView text)
{
    if (text.size() > 20)
        return std::nullopt;
    const QList<QStringView> parts = text.split(u'.');
    if (parts.size() != 3)
        return std::nullopt;
    const auto major = number(parts.at(0));
    const auto minor = number(parts.at(1));
    const auto patch = number(parts.at(2));
    if (!major || !minor || !patch)
        return std::nullopt;
    return ReleaseVersion{*major, *minor, *patch};
}

std::optional<ReleaseVersion> parseTag(QStringView tag)
{
    if (!tag.startsWith(u'v'))
        return std::nullopt;
    return parseVersion(tag.sliced(1));
}

Result<ProjectAddress> parseProjectAddress(const QString &address)
{
    const auto refuse = [&address](const char *why) {
        return makeError(ErrorKind::Malformed, QStringLiteral("project address '%1': %2").arg(address.left(200), QLatin1String(why)));
    };
    const QUrl url(address, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != u"https" || url.host().isEmpty())
        return refuse("not an https address");
    if (url.port() != -1 || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
        return refuse("has a port, a user, a query or a fragment");
    const QString path = url.path(QUrl::FullyEncoded);
    const QStringList parts = path.split(u'/');
    if (parts.size() != 3 || !parts.at(0).isEmpty() || !nameOk(parts.at(1)) || !nameOk(parts.at(2)))
        return refuse("the path is not /ACCOUNT/REPO");
    // What was read must be what was given, so nothing was normalised away.
    if (url.toString(QUrl::FullyEncoded) != address)
        return refuse("not in its plain form");
    return ProjectAddress{url, parts.at(1), parts.at(2)};
}

QUrl releasePage(const ProjectAddress &project, const ReleaseVersion &version)
{
    QUrl page = project.page;
    page.setPath(project.page.path(QUrl::FullyEncoded) + QStringLiteral("/releases/tag/") + version.tag(), QUrl::StrictMode);
    return page;
}

QString latestReleasePath(const ProjectAddress &project)
{
    return QStringLiteral("repos/%1/%2/releases/latest").arg(project.account, project.repository);
}

Result<LatestRelease> parseLatestRelease(QByteArrayView json, const ProjectAddress &project)
{
    if (json.size() > maxAnswerBytes)
        return makeError(ErrorKind::TooLarge,
                         QStringLiteral("latest release: the answer has %1 bytes, the limit is %2").arg(json.size()).arg(maxAnswerBytes));
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toByteArray(), &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return malformed(QStringLiteral("not JSON: %1 at offset %2").arg(parseError.errorString()).arg(parseError.offset));
    if (!document.isObject())
        return malformed(QStringLiteral("the answer is not a JSON object"));
    const QJsonObject release = document.object();
    const QJsonValue tagValue = release.value(QLatin1String("tag_name"));
    if (!tagValue.isString())
        return malformed(QStringLiteral("tag_name is missing or not a string"));
    const QString tag = tagValue.toString();

    LatestRelease latest;
    for (const char *flag : {"draft", "prerelease"}) {
        const QJsonValue value = release.value(QLatin1String(flag));
        if (!value.isUndefined() && !value.isNull() && !value.isBool())
            return malformed(QStringLiteral("%1 is not a boolean").arg(QLatin1String(flag)));
        if (value.toBool(false)) {
            latest.notOffered = QStringLiteral("the latest release %1 is marked %2").arg(tag.left(40), QLatin1String(flag));
            return latest;
        }
    }
    const auto version = parseTag(tag);
    if (!version) {
        latest.notOffered = QStringLiteral("the latest release's tag '%1' is not vX.Y.Z").arg(tag.left(40));
        return latest;
    }
    latest.version = *version;
    latest.page = releasePage(project, *version);

    // The answer's own page counts only when it is the one built above.
    const QJsonValue pageValue = release.value(QLatin1String("html_url"));
    if (pageValue.isString() && pageValue.toString().size() <= 2048) {
        const QUrl given(pageValue.toString(), QUrl::StrictMode);
        latest.pageConfirmed = given.isValid() && given.scheme() == latest.page.scheme() && given.host() == latest.page.host()
                            && given.port() == -1 && given.userInfo().isEmpty() && !given.hasQuery() && !given.hasFragment()
                            && given.path(QUrl::FullyEncoded) == latest.page.path(QUrl::FullyEncoded);
    }
    return latest;
}

} // namespace tavern::releasecheck
