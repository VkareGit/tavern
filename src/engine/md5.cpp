// SPDX-License-Identifier: GPL-3.0-or-later
#include "md5.h"

#include <QCryptographicHash>

namespace tavern {

namespace {

std::optional<quint8> hexDigit(QChar c)
{
    const char16_t u = c.unicode();
    if (u >= u'0' && u <= u'9')
        return static_cast<quint8>(u - u'0');
    if (u >= u'a' && u <= u'f')
        return static_cast<quint8>(u - u'a' + 10);
    if (u >= u'A' && u <= u'F')
        return static_cast<quint8>(u - u'A' + 10);
    return std::nullopt;
}

} // namespace

Md5 md5Of(QByteArrayView data)
{
    const QByteArray digest = QCryptographicHash::hash(data, QCryptographicHash::Md5);
    Md5 key{};
    // QCryptographicHash always returns 16 bytes for MD5; the loop is bounded
    // by the array anyway, so a surprise from the library cannot overrun it.
    for (qsizetype i = 0; i < qsizetype(key.size()) && i < digest.size(); ++i)
        key[static_cast<std::size_t>(i)] = static_cast<quint8>(digest.at(i));
    return key;
}

std::optional<Md5> md5FromHex(QStringView text)
{
    if (text.size() != 32)
        return std::nullopt;
    Md5 key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        const auto high = hexDigit(text.at(static_cast<qsizetype>(2 * i)));
        const auto low = hexDigit(text.at(static_cast<qsizetype>(2 * i + 1)));
        if (!high || !low)
            return std::nullopt;
        key[i] = static_cast<quint8>((*high << 4) | *low);
    }
    return key;
}

QString toHex(const Md5 &key)
{
    static constexpr char digits[] = "0123456789abcdef";
    QString text;
    text.reserve(32);
    for (const quint8 byte : key) {
        text.append(QLatin1Char(digits[byte >> 4]));
        text.append(QLatin1Char(digits[byte & 0x0f]));
    }
    return text;
}

} // namespace tavern
