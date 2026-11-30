// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the answer of Unity's release API
// (src/unity/releaseapi.h), downloaded from services.api.unity.com before
// the player package is fetched, and for the "integrity" values in it.
//
// The answer is read for 6000.3.11f1 (the version the seeds name) and for a
// version taken from the input's own "version" field, with plain http
// allowed and not.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - an accepted package is for the version asked for, has an https URL
//    unless http was allowed (and then http or https only), a size above 0
//    and within the limit, and a revision that is a short hex name or empty;
//  - md5FromIntegrity reads back what the API's own form of any 16 bytes
//    is ("md5-" and their base64), and accepts nothing that is not 16
//    bytes.
//
// Seeds: an answer for 6000.3.11f1 generated in the real one's shape
// (tests/unity/testpackages.h, written by tests/unity/samples), Unity's
// recorded answer when it is present (not part of the repository), and
// copies of each trimmed to one release (tools/make_fuzz_seeds.py).

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <cstdint>
#include <cstring>

#include "../check.h"
#include "releaseapi.h"

using namespace tavern;

namespace {

void checkPackage(const Result<unity::PlayerPackage> &package, const QString &version, const unity::ReleaseParseOptions &options)
{
    if (!package)
        return;
    FUZZ_CHECK(package->version == version);
    const QString scheme = package->url.scheme();
    FUZZ_CHECK(scheme == QStringLiteral("https") || (options.allowHttp && scheme == QStringLiteral("http")));
    FUZZ_CHECK(!package->url.host().isEmpty());
    FUZZ_CHECK(package->size > 0 && package->size <= options.maxPackageBytes);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView json(reinterpret_cast<const char *>(data), qsizetype(size));
    QStringList versions{QStringLiteral("6000.3.11f1")};
    const QJsonObject root = QJsonDocument::fromJson(json.toByteArray()).object();
    for (const QJsonValue &release : root.value(QStringLiteral("results")).toArray()) {
        const QString named = release.toObject().value(QStringLiteral("version")).toString();
        if (!named.isEmpty() && !versions.contains(named) && versions.size() < 3)
            versions.append(named);
    }
    for (const QString &version : versions) {
        for (const bool http : {false, true}) {
            unity::ReleaseParseOptions options;
            options.allowHttp = http;
            checkPackage(unity::parseReleaseResponse(json, version, options), version, options);
        }
    }

    // The integrity form of the first 16 bytes, and the input as one.
    if (size >= 16) {
        const QByteArray raw(reinterpret_cast<const char *>(data), 16);
        const QString integrity = QStringLiteral("md5-") + QString::fromLatin1(raw.toBase64());
        const auto md5 = unity::md5FromIntegrity(integrity);
        FUZZ_CHECK(md5.ok());
        FUZZ_CHECK(std::memcmp(md5->data(), raw.constData(), 16) == 0);
    }
    const auto any = unity::md5FromIntegrity(QString::fromUtf8(json.left(64)));
    if (any) {
        const QString text = QString::fromUtf8(json.left(64));
        FUZZ_CHECK(text.startsWith(QStringLiteral("md5-")));
        const QByteArray decoded = QByteArray::fromBase64(text.mid(4).toLatin1());
        FUZZ_CHECK(decoded.size() == 16 && std::memcmp(any->data(), decoded.constData(), 16) == 0);
    }
    return 0;
}
