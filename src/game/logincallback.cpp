// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7 ("Karta: logowanie Battle.net i token"), facts 1
// and 2 and check 2; see logincallback.h for the accepted form.

#include "logincallback.h"

#include <QByteArray>
#include <QLatin1StringView>

#include <optional>

namespace tavern::game {

// The only way to make a LoginToken: LoginToken's constructor is private
// and this class is its friend, so a token always comes from a callback.
class LoginTokenFactory {
public:
    static LoginToken make(SecretBytes utf8) { return LoginToken(std::move(utf8)); }
};

namespace {

const QByteArrayView callbackScheme = "blizzard-hearthstone";

bool equalsIgnoringAsciiCase(QByteArrayView a, QByteArrayView b)
{
    return a.size() == b.size() && a.compare(b, Qt::CaseInsensitive) == 0;
}

std::optional<unsigned char> hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return static_cast<unsigned char>(c - '0');
    if (c >= 'a' && c <= 'f')
        return static_cast<unsigned char>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F')
        return static_cast<unsigned char>(c - 'A' + 10);
    return std::nullopt;
}

// RFC 3986 percent-decoding into `out`, which has room for in.size() bytes
// (decoding never makes text longer). False on a truncated or non-hex
// escape. Works on SecretBytes so the token never sits in a QByteArray.
bool percentDecode(QByteArrayView in, SecretBytes &out)
{
    for (qsizetype i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c != '%') {
            out.append(static_cast<unsigned char>(c));
            continue;
        }
        if (i + 2 >= in.size())
            return false;
        const auto high = hexValue(in[i + 1]);
        const auto low = hexValue(in[i + 2]);
        if (!high || !low)
            return false;
        out.append(static_cast<unsigned char>(*high << 4 | *low));
        i += 2;
    }
    return true;
}

// A field name, decoded. Names are not secret, so a QByteArray is fine.
std::optional<QByteArray> decodeName(QByteArrayView in)
{
    SecretBytes buffer(static_cast<std::size_t>(in.size()));
    if (!percentDecode(in, buffer))
        return std::nullopt;
    const auto bytes = buffer.bytes();
    return QByteArray(reinterpret_cast<const char *>(bytes.data()), static_cast<qsizetype>(bytes.size()));
}

Failure failure(GameError kind, const char *what)
{
    return makeFailure(kind, QLatin1StringView("login callback: ") + QLatin1StringView(what));
}

} // namespace

GameResult<LoginToken> tokenFromCallback(QByteArrayView url)
{
    const qsizetype schemeEnd = url.indexOf(QByteArrayView("://"));
    if (schemeEnd < 0 || !equalsIgnoringAsciiCase(url.first(schemeEnd), callbackScheme))
        return failure(GameError::NotCallback, "not a blizzard-hearthstone:// address");
    if (url.size() > maxCallbackLength)
        return failure(GameError::TooLarge, "the address is longer than the limit");
    // An encoded address is printable ASCII; anything else means the caller
    // passed a decoded form, whose ST value would be ambiguous.
    for (const char c : url) {
        if (c <= 0x20 || c >= 0x7f)
            return failure(GameError::Malformed, "the address holds bytes outside printable ASCII");
    }

    const QByteArrayView rest = url.sliced(schemeEnd + 3);
    qsizetype authorityEnd = 0;
    while (authorityEnd < rest.size() && rest[authorityEnd] != '/' && rest[authorityEnd] != '?' &&
           rest[authorityEnd] != '#')
        ++authorityEnd;
    const QByteArrayView authority = rest.first(authorityEnd);
    if (!equalsIgnoringAsciiCase(authority, "localhost") && !equalsIgnoringAsciiCase(authority, "localhost:0"))
        return failure(GameError::NotCallback, "not the localhost callback address");

    const QByteArrayView afterAuthority = rest.sliced(authorityEnd);
    qsizetype pathEnd = 0;
    while (pathEnd < afterAuthority.size() && afterAuthority[pathEnd] != '?' && afterAuthority[pathEnd] != '#')
        ++pathEnd;
    const QByteArrayView path = afterAuthority.first(pathEnd);
    if (!path.isEmpty() && path != QByteArrayView("/"))
        return failure(GameError::NotCallback, "not the callback path");

    if (pathEnd >= afterAuthority.size() || afterAuthority[pathEnd] != '?')
        return failure(GameError::NotFound, "no query, so no ST field");
    QByteArrayView query = afterAuthority.sliced(pathEnd + 1);
    if (const qsizetype fragment = query.indexOf('#'); fragment >= 0)
        query = query.first(fragment);

    std::optional<QByteArrayView> rawValue;
    qsizetype start = 0;
    while (start <= query.size()) {
        qsizetype end = query.indexOf('&', start);
        if (end < 0)
            end = query.size();
        const QByteArrayView field = query.sliced(start, end - start);
        start = end + 1;
        if (field.isEmpty())
            continue;
        const qsizetype equals = field.indexOf('=');
        const QByteArrayView rawName = equals < 0 ? field : field.first(equals);
        const auto name = decodeName(rawName);
        if (!name)
            return failure(GameError::Malformed, "a field name has a bad percent escape");
        // Exactly "ST": "STT" and "st" are other fields.
        if (*name != QByteArrayView("ST"))
            continue;
        if (rawValue)
            return failure(GameError::Ambiguous, "the ST field appears more than once");
        rawValue = equals < 0 ? QByteArrayView() : field.sliced(equals + 1);
    }
    if (!rawValue)
        return failure(GameError::NotFound, "no ST field");
    if (rawValue->isEmpty())
        return failure(GameError::NotFound, "the ST field is empty");

    SecretBytes token(static_cast<std::size_t>(rawValue->size()));
    if (!percentDecode(*rawValue, token))
        return failure(GameError::Malformed, "the ST value has a bad percent escape");
    if (token.size() > maxTokenLength)
        return failure(GameError::TooLarge, "the ST value is longer than the limit");
    const auto bytes = token.bytes();
    const QByteArrayView view(reinterpret_cast<const char *>(bytes.data()), static_cast<qsizetype>(bytes.size()));
    if (!view.isValidUtf8())
        return failure(GameError::Malformed, "the ST value is not UTF-8");
    for (const unsigned char byte : bytes) {
        // The game reads the file as a line of text; a control byte (an
        // escaped newline or NUL) cannot be part of a real token.
        if (byte < 0x20 || byte == 0x7f)
            return failure(GameError::Malformed, "the ST value holds a control byte");
    }
    return LoginTokenFactory::make(std::move(token));
}

} // namespace tavern::game
