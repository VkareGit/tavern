// SPDX-License-Identifier: GPL-3.0-or-later
#include "contentrange.h"

#include <limits>

namespace tavern::net {

namespace {

// Reads digits from text[pos...] as long as there are any; refuses no digits
// and values above qint64's maximum.
std::optional<qint64> readNumber(QByteArrayView text, qsizetype &pos)
{
    const qsizetype start = pos;
    qint64 value = 0;
    constexpr qint64 max = std::numeric_limits<qint64>::max();
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
        const qint64 digit = text[pos] - '0';
        if (value > (max - digit) / 10)
            return std::nullopt;
        value = value * 10 + digit;
        ++pos;
    }
    if (pos == start)
        return std::nullopt;
    return value;
}

} // namespace

std::optional<qint64> parseContentLength(QByteArrayView text)
{
    qsizetype pos = 0;
    const auto value = readNumber(text, pos);
    if (!value || pos != text.size())
        return std::nullopt;
    return value;
}

std::optional<ContentRange> parseContentRange(QByteArrayView text)
{
    // The unit is case-insensitive in RFC 9110, and exactly one space
    // separates it from the range in every server seen; anything else is
    // refused rather than guessed.
    constexpr QByteArrayView unit("bytes ");
    if (text.size() < unit.size() || text.first(unit.size()).compare(unit, Qt::CaseInsensitive) != 0)
        return std::nullopt;
    qsizetype pos = unit.size();
    ContentRange range;
    const auto first = readNumber(text, pos);
    if (!first || pos >= text.size() || text[pos] != '-')
        return std::nullopt;
    ++pos;
    const auto last = readNumber(text, pos);
    if (!last || pos >= text.size() || text[pos] != '/')
        return std::nullopt;
    ++pos;
    range.first = *first;
    range.last = *last;
    if (pos < text.size() && text[pos] == '*') {
        ++pos;
    } else {
        const auto complete = readNumber(text, pos);
        if (!complete)
            return std::nullopt;
        range.complete = *complete;
    }
    if (pos != text.size() || range.first > range.last)
        return std::nullopt;
    if (range.complete >= 0 && range.last >= range.complete)
        return std::nullopt;
    return range;
}

} // namespace tavern::net
