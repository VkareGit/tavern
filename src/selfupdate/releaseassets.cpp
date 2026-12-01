// SPDX-License-Identifier: GPL-3.0-or-later
// A release's files, their addresses and their checksums (releaseassets.h,
// which names the sources).
#include "releaseassets.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

namespace tavern::selfupdate {

namespace {

using releasecheck::ReleaseVersion;

bool hostBelow(const QString &host, const QString &domain)
{
    return host == domain || host.endsWith(u'.' + domain);
}

bool sameAddress(const QUrl &a, const QUrl &b)
{
    return a.scheme() == b.scheme() && a.host() == b.host() && a.port() == b.port() && a.userInfo().isEmpty() && b.userInfo().isEmpty()
        && !a.hasQuery() && !a.hasFragment() && a.path(QUrl::FullyEncoded) == b.path(QUrl::FullyEncoded);
}

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("latest release: ") + message);
}

std::optional<int> hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return std::nullopt;
}

} // namespace

bool isLoopbackHttp(const QUrl &url)
{
    if (url.scheme() != u"http")
        return false;
    if (url.host() == u"localhost")
        return true;
    const QHostAddress address(url.host());
    return !address.isNull() && address.isLoopback();
}

bool addressAllowed(const QUrl &url, const Origins &origins)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty())
        return false;
    if (url.scheme() != u"https" && !(origins.loopbackHttp && isLoopbackHttp(url)))
        return false;
    const QString host = url.host().toLower();
    if (host == origins.apiBase.host().toLower() || host == origins.project.page.host().toLower())
        return true;
    for (const QString &storage : origins.storageHosts)
        if (!storage.isEmpty() && hostBelow(host, storage.toLower()))
            return true;
    return false;
}

QString imageName(const ReleaseVersion &version)
{
    return QStringLiteral("Tavern-%1-x86_64.AppImage").arg(version.text());
}

QUrl downloadBase(const releasecheck::ProjectAddress &project, const ReleaseVersion &version)
{
    QUrl base = project.page;
    base.setPath(project.page.path(QUrl::FullyEncoded) + QStringLiteral("/releases/download/") + version.tag() + u'/', QUrl::StrictMode);
    return base;
}

Result<LatestFiles> parseLatestFiles(QByteArrayView json, const Origins &origins)
{
    // The version, and whether it is offered at all, as the release check
    // reads them.
    const auto latest = releasecheck::parseLatestRelease(json, origins.project);
    if (!latest)
        return latest.error();
    LatestFiles result;
    if (!latest->version) {
        result.notOffered = latest->notOffered;
        return result;
    }
    const QJsonObject release = QJsonDocument::fromJson(json.toByteArray()).object();
    const QJsonValue assetsValue = release.value(QLatin1String("assets"));
    if (!assetsValue.isArray())
        return malformed(QStringLiteral("assets is missing or not a list"));
    const QJsonArray assets = assetsValue.toArray();

    ReleaseFiles files;
    files.version = *latest->version;
    files.page = latest->page;
    const QUrl base = downloadBase(origins.project, files.version);
    const auto find = [&](const QString &name, qint64 limit, Asset &asset) -> std::optional<Error> {
        int found = 0;
        for (const QJsonValue &value : assets) {
            const QJsonObject object = value.toObject();
            if (object.value(QLatin1String("name")).toString() != name)
                continue;
            ++found;
            const QJsonValue size = object.value(QLatin1String("size"));
            if (!size.isDouble() || size.toDouble() < 1 || size.toDouble() != double(qint64(size.toDouble())))
                return malformed(QStringLiteral("the size of %1 is not a positive whole number").arg(name));
            asset.size = qint64(size.toDouble());
            if (asset.size > limit)
                return makeError(ErrorKind::TooLarge,
                                 QStringLiteral("latest release: %1 has %2 bytes, the limit is %3").arg(name).arg(asset.size).arg(limit));
            const QString given = object.value(QLatin1String("browser_download_url")).toString().left(2048);
            asset.name = name;
            asset.url = QUrl(base.toString(QUrl::FullyEncoded) + name, QUrl::StrictMode);
            // The answer may only confirm the address built from the
            // project's own; any other is refused, not followed.
            if (!sameAddress(QUrl(given, QUrl::StrictMode), asset.url) || !addressAllowed(asset.url, origins))
                return malformed(QStringLiteral("the address of %1 is '%2', not %3").arg(name, given.left(200), asset.url.toString()));
        }
        if (found == 0)
            return makeError(ErrorKind::NotFound, QStringLiteral("latest release: %1 has no file %2").arg(files.version.tag(), name));
        if (found > 1)
            return makeError(ErrorKind::Ambiguous, QStringLiteral("latest release: %1 lists %2 twice").arg(files.version.tag(), name));
        return std::nullopt;
    };
    if (const auto failed = find(imageName(files.version), maxImageBytes, files.image))
        return *failed;
    if (const auto failed = find(QString::fromLatin1(sumsName), maxSumsBytes, files.sums))
        return *failed;
    result.files = files;
    return result;
}

Result<QByteArray> sumFor(QByteArrayView sums, const QString &name)
{
    if (sums.size() > maxSumsBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("SHA256SUMS has %1 bytes, the limit is %2").arg(sums.size()).arg(maxSumsBytes));
    const QByteArray wanted = name.toUtf8();
    std::optional<QByteArray> found;
    const QByteArray text = sums.toByteArray();
    for (QByteArrayView line : text.split('\n')) {
        if (line.endsWith('\r'))
            line.chop(1);
        // "<64 hex> <space or *><name>": the name after exactly one space
        // and a mode character.
        if (line.size() < 66 || line.at(64) != ' ' || (line.at(65) != ' ' && line.at(65) != '*'))
            continue;
        const QByteArrayView fileName = line.sliced(66);
        if (fileName != wanted)
            continue;
        QByteArray digest;
        digest.reserve(32);
        for (qsizetype i = 0; i < 64; i += 2) {
            const auto high = hexValue(line.at(i));
            const auto low = hexValue(line.at(i + 1));
            if (!high || !low)
                return makeError(ErrorKind::Malformed, QStringLiteral("SHA256SUMS: the line for %1 is not 64 hexadecimal digits").arg(name));
            digest.append(char((*high << 4) | *low));
        }
        if (found)
            return makeError(ErrorKind::Ambiguous, QStringLiteral("SHA256SUMS names %1 twice").arg(name));
        found = digest;
    }
    if (!found)
        return makeError(ErrorKind::NotFound, QStringLiteral("SHA256SUMS has no line for %1").arg(name));
    return *found;
}

bool looksLikeAppImage(QByteArrayView head)
{
    return head.size() >= 11 && head.first(4) == QByteArrayView("\x7f" "ELF") && head.sliced(8, 3) == QByteArrayView("AI\x02", 3);
}

} // namespace tavern::selfupdate
