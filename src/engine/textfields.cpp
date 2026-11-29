// SPDX-License-Identifier: GPL-3.0-or-later
#include "textfields.h"

#include <QStringDecoder>

namespace tavern {

Result<QString> decodeText(QByteArrayView data, QLatin1StringView what)
{
    if (data.size() > maxTextSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("%1 is %2 bytes, more than the limit of %3")
                                                  .arg(what)
                                                  .arg(data.size())
                                                  .arg(maxTextSize));
    // Stateless: the whole response is one piece, and an incomplete sequence
    // at its end must be an error rather than state carried to a next call.
    // No ConvertInitialBom: a BOM stays a character and makes the first
    // column or field name unknown, which reports the problem instead of
    // hiding it.
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    QString text = decoder.decode(data);
    if (decoder.hasError())
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 is not valid UTF-8").arg(what));
    return text;
}

QList<QStringView> splitLines(QStringView text)
{
    QList<QStringView> lines;
    qsizetype start = 0;
    while (start <= text.size()) {
        qsizetype end = text.indexOf(u'\n', start);
        if (end < 0)
            end = text.size();
        QStringView line = text.sliced(start, end - start);
        if (line.endsWith(u'\r') && end < text.size())
            line.chop(1);
        lines.append(line);
        start = end + 1;
    }
    return lines;
}

std::optional<quint64> parseDecimal(QStringView text, quint64 max)
{
    if (text.isEmpty())
        return std::nullopt;
    quint64 value = 0;
    for (const QChar c : text) {
        const char16_t u = c.unicode();
        if (u < u'0' || u > u'9')
            return std::nullopt;
        const auto digit = static_cast<quint64>(u - u'0');
        // value * 10 + digit <= max, written so that nothing can overflow.
        if (digit > max || value > (max - digit) / 10)
            return std::nullopt;
        value = value * 10 + digit;
    }
    return value;
}

namespace {

bool isAsciiAlnum(char16_t u)
{
    return (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z') || (u >= u'0' && u <= u'9');
}

} // namespace

bool isValidHost(QStringView host)
{
    const qsizetype colon = host.indexOf(u':');
    const QStringView name = colon < 0 ? host : host.first(colon);
    if (name.isEmpty() || name.size() > 253)
        return false;
    for (const QChar c : name) {
        const char16_t u = c.unicode();
        if (!isAsciiAlnum(u) && u != u'.' && u != u'-')
            return false;
    }
    if (colon >= 0) {
        const auto port = parseDecimal(host.sliced(colon + 1), 65535);
        if (!port || *port == 0)
            return false;
    }
    return true;
}

bool isValidCdnPath(QStringView path)
{
    if (path.isEmpty())
        return false;
    for (const QStringView segment : path.split(u'/')) {
        if (segment.isEmpty() || segment == u"." || segment == u"..")
            return false;
        for (const QChar c : segment) {
            const char16_t u = c.unicode();
            if (!isAsciiAlnum(u) && u != u'.' && u != u'_' && u != u'-')
                return false;
        }
    }
    return true;
}

} // namespace tavern
