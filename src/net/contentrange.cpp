// SPDX-License-Identifier: GPL-3.0-or-later
#include "contentrange.h"

#include <array>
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

// Exactly `count` digits at text[pos...].
std::optional<int> readDigits(QByteArrayView text, qsizetype pos, int count)
{
    if (pos + count > text.size())
        return std::nullopt;
    int value = 0;
    for (int i = 0; i < count; ++i) {
        const char c = text[pos + i];
        if (c < '0' || c > '9')
            return std::nullopt;
        value = value * 10 + (c - '0');
    }
    return value;
}

// Three letters at text[pos...] that are names[i], as written in RFC 9110
// (case-sensitive there); the index or -1.
template <std::size_t N>
int readName(QByteArrayView text, qsizetype pos, const std::array<const char *, N> &names)
{
    if (pos + 3 > text.size())
        return -1;
    for (std::size_t i = 0; i < N; ++i)
        if (text.sliced(pos, 3) == QByteArrayView(names[i], 3))
            return int(i);
    return -1;
}

// Days from 1970-01-01 to a date of the proleptic Gregorian calendar
// (H. Hinnant, "chrono-Compatible Low-Level Date Algorithms",
// https://howardhinnant.github.io/date_algorithms.html#days_from_civil).
qint64 daysFromCivil(qint64 year, int month, int day)
{
    year -= month <= 2 ? 1 : 0;
    const qint64 era = (year >= 0 ? year : year - 399) / 400;
    const qint64 yearOfEra = year - era * 400;
    const qint64 dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const qint64 dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return era * 146097 + dayOfEra - 719468;
}

int daysInMonth(int year, int month)
{
    static constexpr std::array<int, 12> days{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : days[std::size_t(month - 1)];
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

bool isStrongEntityTag(QByteArrayView text)
{
    if (text.size() < 2 || text.front() != '"' || text.back() != '"')
        return false;
    for (const char c : text.sliced(1, text.size() - 2)) {
        const auto byte = static_cast<unsigned char>(c);
        if (!(byte == 0x21 || (byte >= 0x23 && byte <= 0x7e) || byte >= 0x80))
            return false;
    }
    return true;
}

std::optional<qint64> parseHttpDate(QByteArrayView text)
{
    // IMF-fixdate = day-name "," SP 2DIGIT SP month SP 4DIGIT SP
    //               2DIGIT ":" 2DIGIT ":" 2DIGIT SP "GMT", 29 bytes.
    static constexpr std::array<const char *, 7> days{"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    static constexpr std::array<const char *, 12> months{"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (text.size() != 29 || text.sliced(3, 2) != QByteArrayView(", ") || text[7] != ' ' || text[11] != ' ' || text[16] != ' '
        || text[19] != ':' || text[22] != ':' || text.sliced(25) != QByteArrayView(" GMT"))
        return std::nullopt;
    const int weekday = readName(text, 0, days);
    const auto day = readDigits(text, 5, 2);
    const int month = readName(text, 8, months);
    const auto year = readDigits(text, 12, 4);
    const auto hour = readDigits(text, 17, 2);
    const auto minute = readDigits(text, 20, 2);
    const auto second = readDigits(text, 23, 2);
    if (weekday < 0 || month < 0 || !day || !year || !hour || !minute || !second)
        return std::nullopt;
    // 60 is a leap second, which the grammar allows.
    if (*hour > 23 || *minute > 59 || *second > 60)
        return std::nullopt;
    if (*day < 1 || *day > daysInMonth(*year, month + 1))
        return std::nullopt;
    const qint64 sinceEpoch = daysFromCivil(*year, month + 1, *day);
    // 1970-01-01 was a Thursday (index 3 from Monday).
    if (((sinceEpoch % 7 + 7 + 3) % 7) != weekday)
        return std::nullopt;
    return sinceEpoch * 86'400 + qint64(*hour) * 3'600 + qint64(*minute) * 60 + qint64(*second);
}

bool isStrongLastModified(QByteArrayView lastModified, QByteArrayView date)
{
    const auto modified = parseHttpDate(lastModified);
    const auto sent = parseHttpDate(date);
    return modified && sent && *modified <= *sent - 60;
}

} // namespace tavern::net
