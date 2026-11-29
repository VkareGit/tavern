// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the address the Battle.net login returns to: the
// token reader (src/game/logincallback.h), the shape recorder
// (src/login/callbackshape.h) and the login view's address policy
// (src/login/loginpolicy.h). The address comes from a web page or from the
// browser through the scheme handler, so every byte of it is foreign.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - an accepted token is 1..maxTokenLength bytes of printable text, and the
//    login view's policy calls that address a callback (otherwise the view
//    would show the page instead of handing the address over);
//  - no failure message holds the ST value: the message for the input is
//    compared with the message for the same address with the value replaced
//    by another of the same length, and the value may appear only where the
//    replaced one does too (that is, in Tavern's own text);
//  - the shape record keeps only names: every field name is a short name of
//    letters, digits, "_", "-", "." or a placeholder in angle brackets, and
//    the record never holds an accepted token unless the address also uses
//    it as a field name or host;
//  - the address as logged never shows the query: it does not change when
//    only the ST value does.
//
// The seeds are the callback shape recorded from a real login (task 70, its
// field names in order, with made-up values) and the card's examples.

#include <QByteArray>
#include <QJsonDocument>
#include <QUrl>

#include <cstdint>

#include "../check.h"
#include "callbackshape.h"
#include "logincallback.h"
#include "loginpolicy.h"

using namespace tavern;

namespace {

// Where the raw ST value sits in the address's query: after the first "?",
// at "?ST=" or "&ST=", up to the next "&" or "#". Empty when there is none.
QByteArrayView rawValue(QByteArrayView url, qsizetype *at)
{
    const qsizetype query = url.indexOf('?');
    const qsizetype fragment = url.indexOf('#');
    if (query < 0 || (fragment >= 0 && fragment < query))
        return {};
    for (const char *marker : {"?ST=", "&ST="}) {
        const qsizetype found = url.indexOf(QByteArrayView(marker), query);
        if (found >= 0 && fragment >= 0 && found > fragment)
            continue;
        if (found < 0)
            continue;
        const qsizetype start = found + 4;
        qsizetype end = start;
        while (end < url.size() && url[end] != '&' && url[end] != '#')
            ++end;
        *at = start;
        return url.sliced(start, end - start);
    }
    return {};
}

bool isNameChar(QChar c)
{
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') || c == u'_' || c == u'-'
           || c == u'.';
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArray input(reinterpret_cast<const char *>(data), qsizetype(size));
    const QUrl url = QUrl::fromEncoded(input);
    const login::LoginPolicy policy = login::battleNetPolicy();

    const auto token = game::tokenFromCallback(input);
    QByteArray tokenText;
    if (token) {
        const auto bytes = token->utf8ForEncryption();
        FUZZ_CHECK(!bytes.empty() && bytes.size() <= game::maxTokenLength);
        for (const unsigned char c : bytes)
            FUZZ_CHECK(c >= 0x20 && c != 0x7f);
        tokenText = QByteArray(reinterpret_cast<const char *>(bytes.data()), qsizetype(bytes.size()));
        FUZZ_CHECK(login::isCallbackScheme(url));
        FUZZ_CHECK(login::classify(policy, url, true) == login::Verdict::Callback);
    } else {
        qsizetype at = 0;
        const QByteArrayView value = rawValue(input, &at);
        if (value.size() >= 6) {
            QByteArray other = input;
            other.replace(at, value.size(), QByteArray(value.size(), value.front() == 'Q' ? 'R' : 'Q'));
            const auto otherToken = game::tokenFromCallback(other);
            const QString message = token.failure().message;
            const QString otherMessage = otherToken ? QString() : otherToken.failure().message;
            const QString text = QString::fromLatin1(value);
            FUZZ_CHECK(!message.contains(text) || otherMessage.contains(text));
        }
    }

    const login::CallbackShape shape = login::describeCallback(input);
    for (const QString &name : shape.fieldNames) {
        FUZZ_CHECK(!name.isEmpty());
        if (name.startsWith(u'<')) {
            FUZZ_CHECK(name.endsWith(u'>'));
            continue;
        }
        FUZZ_CHECK(name.size() <= 64);
        for (const QChar c : name)
            FUZZ_CHECK(isNameChar(c));
    }
    const QJsonObject record = login::callbackShapeRecord(shape, QStringLiteral("web-view"), QStringLiteral("token-saved"));
    const QByteArray recorded = QJsonDocument(record).toJson(QJsonDocument::Compact);
    if (tokenText.size() >= 8) {
        const QString token16 = QString::fromUtf8(tokenText);
        const bool usedAsName = shape.fieldNames.contains(token16) || shape.host.contains(token16, Qt::CaseInsensitive)
                                || shape.scheme.contains(token16, Qt::CaseInsensitive);
        FUZZ_CHECK(usedAsName || !recorded.contains(tokenText));
    }

    // The address as logged holds nothing of the query: it is the same text
    // whatever the ST value is.
    const QString logged = login::describeForLog(policy, url);
    FUZZ_CHECK(!logged.contains(u'?'));
    qsizetype valueAt = 0;
    const QByteArrayView value = rawValue(input, &valueAt);
    if (!value.isEmpty()) {
        QByteArray other = input;
        other.replace(valueAt, value.size(), QByteArray(value.size(), value.front() == 'Q' ? 'R' : 'Q'));
        FUZZ_CHECK(login::describeForLog(policy, QUrl::fromEncoded(other)) == logged);
    }
    login::classify(policy, url, false);
    login::displayHost(url);
    return 0;
}
