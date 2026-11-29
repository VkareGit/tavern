// SPDX-License-Identifier: GPL-3.0-or-later
#include "releaseapi.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

#include <cmath>

namespace tavern::unity {

namespace {

Error malformed(const QString &message) { return makeError(ErrorKind::Malformed, "release API: " + message); }

struct Candidate {
    QString architecture;
    QUrl url;
    qint64 size = 0;
    Md5 md5{};
};

Result<qint64> byteSize(const QJsonValue &value, const ReleaseParseOptions &options)
{
    const QJsonObject size = value.toObject();
    if (!value.isObject() || size.value(QLatin1String("unit")).toString() != u"BYTE")
        return malformed(QStringLiteral("downloadSize is not an object with unit BYTE"));
    const QJsonValue number = size.value(QLatin1String("value"));
    // JSON numbers arrive as doubles: only whole values up to 2^53 are exact.
    const double raw = number.toDouble(-1);
    if (!number.isDouble() || raw <= 0 || raw != std::floor(raw) || raw > 9007199254740992.0)
        return malformed(QStringLiteral("downloadSize.value is not a positive whole number"));
    const auto bytes = static_cast<qint64>(raw);
    if (bytes > options.maxPackageBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("release API: the package has %1 bytes, the limit is %2")
                                                  .arg(bytes)
                                                  .arg(options.maxPackageBytes));
    return bytes;
}

Result<Candidate> readModule(const QJsonObject &module, const QString &architecture, const ReleaseParseOptions &options)
{
    const QString type = module.value(QLatin1String("type")).toString();
    if (type != u"PKG")
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("release API: the linux-mono module is of type '%1', not PKG").arg(type));
    const QJsonValue urlValue = module.value(QLatin1String("url"));
    const QUrl url(urlValue.toString(), QUrl::StrictMode);
    const bool schemeOk = url.scheme() == u"https" || (options.allowHttp && url.scheme() == u"http");
    if (!urlValue.isString() || !url.isValid() || !schemeOk || url.host().isEmpty() || !url.path().endsWith(QLatin1String(".pkg"))
        || url.hasFragment() || !url.userInfo().isEmpty())
        return malformed(QStringLiteral("linux-mono url '%1' is not an https URL of a .pkg").arg(urlValue.toString().left(200)));
    auto size = byteSize(module.value(QLatin1String("downloadSize")), options);
    if (!size)
        return size.error();
    auto md5 = md5FromIntegrity(module.value(QLatin1String("integrity")).toString());
    if (!md5)
        return md5.error();
    return Candidate{architecture, url, *size, *md5};
}

} // namespace

QString releaseQueryPath(const QString &version)
{
    return QStringLiteral("unity/editor/release/v1/releases?version=") + QString::fromLatin1(QUrl::toPercentEncoding(version));
}

Result<Md5> md5FromIntegrity(QStringView integrity)
{
    if (!integrity.startsWith(u"md5-"))
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("release API: integrity '%1' is not an MD5 (md5-...)").arg(integrity.left(80)));
    const QStringView encoded = integrity.sliced(4);
    if (encoded.size() != 24)
        return malformed(QStringLiteral("integrity '%1' does not hold 16 bytes").arg(integrity.left(80)));
    const auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.size() != 16)
        return malformed(QStringLiteral("integrity '%1' is not base64 of 16 bytes").arg(integrity.left(80)));
    Md5 md5{};
    for (std::size_t i = 0; i < md5.size(); ++i)
        md5[i] = static_cast<quint8>(decoded.decoded.at(qsizetype(i)));
    return md5;
}

Result<PlayerPackage> parseReleaseResponse(QByteArrayView json, const QString &version, const ReleaseParseOptions &options)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(json.toByteArray(), &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return malformed(QStringLiteral("not JSON: %1 at offset %2").arg(parseError.errorString()).arg(parseError.offset));
    if (!document.isObject())
        return malformed(QStringLiteral("the answer is not a JSON object"));
    const QJsonValue resultsValue = document.object().value(QLatin1String("results"));
    if (!resultsValue.isArray())
        return malformed(QStringLiteral("no results array"));

    // The query names one version, but the answer is only trusted for the
    // release that says it is that version.
    QJsonObject release;
    int matches = 0;
    QStringList others;
    for (const QJsonValue &value : resultsValue.toArray()) {
        const QString name = value.toObject().value(QLatin1String("version")).toString();
        if (name == version) {
            release = value.toObject();
            ++matches;
        } else {
            others << (name.isEmpty() ? QStringLiteral("(no version)") : name.left(40));
        }
    }
    if (matches == 0)
        return makeError(ErrorKind::NotFound, QStringLiteral("release API: no release %1 in the answer (it lists: %2)")
                                                  .arg(version, others.isEmpty() ? QStringLiteral("nothing") : others.join(u", ")));
    if (matches > 1)
        return makeError(ErrorKind::Ambiguous, QStringLiteral("release API: %1 results for release %2").arg(matches).arg(version));

    static const QRegularExpression revisionPattern(QStringLiteral("^[0-9a-f]{12}$"));
    const QString revision = release.value(QLatin1String("shortRevision")).toString();
    if (!revisionPattern.match(revision).hasMatch())
        return malformed(QStringLiteral("shortRevision '%1' is not 12 hex digits").arg(revision.left(40)));

    const QJsonValue downloads = release.value(QLatin1String("downloads"));
    if (!downloads.isArray())
        return malformed(QStringLiteral("release %1 has no downloads array").arg(version));
    std::vector<Candidate> candidates;
    int macEditors = 0;
    for (const QJsonValue &value : downloads.toArray()) {
        const QJsonObject download = value.toObject();
        if (download.value(QLatin1String("platform")).toString() != u"MAC_OS")
            continue;
        ++macEditors;
        const QString architecture = download.value(QLatin1String("architecture")).toString();
        const QJsonValue modules = download.value(QLatin1String("modules"));
        if (!modules.isArray())
            return malformed(QStringLiteral("the MAC_OS %1 editor has no modules array").arg(architecture));
        int found = 0;
        for (const QJsonValue &moduleValue : modules.toArray()) {
            const QJsonObject module = moduleValue.toObject();
            if (module.value(QLatin1String("id")).toString() != u"linux-mono")
                continue;
            if (++found > 1)
                return makeError(ErrorKind::Ambiguous,
                                 QStringLiteral("release API: the MAC_OS %1 editor lists linux-mono twice").arg(architecture));
            auto candidate = readModule(module, architecture, options);
            if (!candidate)
                return candidate.error();
            candidates.push_back(std::move(*candidate));
        }
    }
    if (macEditors == 0)
        return makeError(ErrorKind::NotFound, QStringLiteral("release API: release %1 has no MAC_OS editor").arg(version));
    if (candidates.empty())
        return makeError(ErrorKind::NotFound,
                         QStringLiteral("release API: no MAC_OS editor of %1 has a linux-mono module").arg(version));
    for (const Candidate &other : candidates) {
        const Candidate &first = candidates.front();
        if (other.url != first.url || other.size != first.size || other.md5 != first.md5)
            return makeError(ErrorKind::Ambiguous,
                             QStringLiteral("release API: the %1 and %2 editors name different linux-mono packages (%3, %4)")
                                 .arg(first.architecture, other.architecture, first.url.toString(), other.url.toString()));
    }
    const Candidate &chosen = candidates.front();
    return PlayerPackage{version, revision, chosen.url, chosen.size, chosen.md5};
}

} // namespace tavern::unity
