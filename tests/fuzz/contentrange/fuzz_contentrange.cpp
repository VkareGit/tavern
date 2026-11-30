// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the response headers a ranged download trusts
// (src/net/contentrange.h): Content-Length and Content-Range, and the two
// validators a resumed download puts into If-Range: a strong
// ETag and an IMF-fixdate Last-Modified.
//
// The parsers are compared with a second implementation written here from
// RFC 9110 (8.6 and 14.4) in a different way: split at the separators first,
// then read each number with std::from_chars, which reports overflow on its
// own. Both must accept the same inputs with the same numbers. Two more
// properties tie the parser to the headers Tavern expects to see:
//
//  - whatever is accepted prints back ("bytes F-L/C") to the same text, up
//    to the case of the unit and leading zeros, and parses to the same range;
//  - a range made from the input's own numbers, printed the way a server
//    does, is accepted exactly when it is satisfiable (first <= last <
//    complete).
//
// The validators are compared with models too: the entity tag with a
// byte-class loop written from RFC 9110 8.8.3, the date with std::chrono's
// calendar (year_month_day, weekday, sys_seconds) instead of the parser's
// own day count; an accepted date prints back to the same 29 bytes, and a
// date made from the input's numbers, printed, parses to its seconds.
//
// The seeds are the Content-Range values bin/record-fixtures saved with the
// recorded ranges (the index.json of every build the seeds are cut from:
// the synthetic builds and any recording) and hand-written edge cases.

#include <QByteArray>
#include <QByteArrayView>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string_view>

#include <fuzzer/FuzzedDataProvider.h>

#include "../check.h"
#include "contentrange.h"

using namespace tavern::net;

namespace {

std::optional<qint64> modelNumber(std::string_view text)
{
    if (text.empty())
        return std::nullopt;
    for (const char c : text)
        if (c < '0' || c > '9')
            return std::nullopt;
    qint64 value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size())
        return std::nullopt;
    return value;
}

std::optional<ContentRange> modelRange(std::string_view text)
{
    if (text.size() < 6)
        return std::nullopt;
    for (std::size_t i = 0; i < 5; ++i) {
        const char c = text[i] >= 'A' && text[i] <= 'Z' ? char(text[i] - 'A' + 'a') : text[i];
        if (c != "bytes"[i])
            return std::nullopt;
    }
    if (text[5] != ' ')
        return std::nullopt;
    const std::string_view rest = text.substr(6);
    const std::size_t dash = rest.find('-');
    const std::size_t slash = rest.find('/');
    if (dash == std::string_view::npos || slash == std::string_view::npos || slash < dash)
        return std::nullopt;
    const auto first = modelNumber(rest.substr(0, dash));
    const auto last = modelNumber(rest.substr(dash + 1, slash - dash - 1));
    const std::string_view tail = rest.substr(slash + 1);
    if (!first || !last)
        return std::nullopt;
    ContentRange range{*first, *last, -1};
    if (tail != "*") {
        const auto complete = modelNumber(tail);
        if (!complete)
            return std::nullopt;
        range.complete = *complete;
    }
    if (range.first > range.last || (range.complete >= 0 && range.last >= range.complete))
        return std::nullopt;
    return range;
}

bool same(const std::optional<ContentRange> &a, const std::optional<ContentRange> &b)
{
    if (a.has_value() != b.has_value())
        return false;
    return !a || (a->first == b->first && a->last == b->last && a->complete == b->complete);
}

QByteArray print(const ContentRange &range)
{
    return "bytes " + QByteArray::number(range.first) + '-' + QByteArray::number(range.last) + '/'
           + (range.complete == -1 ? QByteArray("*") : QByteArray::number(range.complete));
}

bool modelEntityTag(std::string_view text)
{
    if (text.size() < 2 || text.front() != '"' || text.back() != '"')
        return false;
    for (std::size_t i = 1; i + 1 < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        const bool etagc = c == 0x21 || (c >= 0x23 && c <= 0x7e) || c >= 0x80;
        if (!etagc)
            return false;
    }
    return true;
}

constexpr std::array<std::string_view, 7> dayNames{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr std::array<std::string_view, 12> monthNames{"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::optional<int> modelDigits(std::string_view text)
{
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9')
            return std::nullopt;
        value = value * 10 + (c - '0');
    }
    return value;
}

std::optional<qint64> modelDate(std::string_view text)
{
    using namespace std::chrono;
    if (text.size() != 29 || text.substr(3, 2) != ", " || text[7] != ' ' || text[11] != ' ' || text[16] != ' ' || text[19] != ':'
        || text[22] != ':' || text.substr(25) != " GMT")
        return std::nullopt;
    int weekdayIndex = -1;
    for (std::size_t i = 0; i < dayNames.size(); ++i)
        if (text.substr(0, 3) == dayNames[i])
            weekdayIndex = int(i);
    int monthIndex = -1;
    for (std::size_t i = 0; i < monthNames.size(); ++i)
        if (text.substr(8, 3) == monthNames[i])
            monthIndex = int(i);
    const auto d = modelDigits(text.substr(5, 2));
    const auto y = modelDigits(text.substr(12, 4));
    const auto hh = modelDigits(text.substr(17, 2));
    const auto mm = modelDigits(text.substr(20, 2));
    const auto ss = modelDigits(text.substr(23, 2));
    if (weekdayIndex < 0 || monthIndex < 0 || !d || !y || !hh || !mm || !ss || *hh > 23 || *mm > 59 || *ss > 60)
        return std::nullopt;
    const year_month_day date{year{*y}, month{unsigned(monthIndex + 1)}, day{unsigned(*d)}};
    if (!date.ok())
        return std::nullopt;
    const sys_days days{date};
    if (weekday{days}.c_encoding() != unsigned(weekdayIndex))
        return std::nullopt;
    return (days.time_since_epoch().count() * 86400LL) + *hh * 3600LL + *mm * 60LL + *ss;
}

// seconds -> IMF-fixdate; second 60 cannot be told from the next minute's
// 0, so a leap second prints as the parser's own reading of it.
QByteArray printDate(qint64 seconds)
{
    using namespace std::chrono;
    const sys_days days{floor<std::chrono::days>(sys_seconds{std::chrono::seconds{seconds}})};
    const qint64 rest = seconds - days.time_since_epoch().count() * 86400LL;
    const year_month_day date{days};
    char text[40];
    std::snprintf(text, sizeof text, "%s, %02u %s %04d %02lld:%02lld:%02lld GMT", dayNames[weekday{days}.c_encoding()].data(),
                  unsigned(date.day()), monthNames[unsigned(date.month()) - 1].data(), int(date.year()), rest / 3600, rest / 60 % 60,
                  rest % 60);
    return QByteArray(text);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const std::string_view text(reinterpret_cast<const char *>(data), size);
    const QByteArrayView view(text.data(), qsizetype(text.size()));

    const auto length = parseContentLength(view);
    const auto modelLength = modelNumber(text);
    FUZZ_CHECK(length == modelLength);

    const auto range = parseContentRange(view);
    FUZZ_CHECK(same(range, modelRange(text)));
    if (range) {
        const QByteArray printed = print(*range);
        FUZZ_CHECK(same(parseContentRange(printed), range));
        FUZZ_CHECK(printed.size() <= view.size());
    }

    // A server's own header from three numbers the input picks.
    FuzzedDataProvider provider(data, size);
    ContentRange made;
    made.first = provider.ConsumeIntegral<qint64>();
    made.last = provider.ConsumeIntegral<qint64>();
    made.complete = provider.ConsumeBool() ? -1 : provider.ConsumeIntegral<qint64>();
    if (made.first >= 0 && made.last >= 0) {
        const bool satisfiable = made.first <= made.last && (made.complete < 0 || made.last < made.complete);
        const auto back = parseContentRange(print(made));
        if (made.complete < -1 || !satisfiable) {
            FUZZ_CHECK(!back);
        } else {
            FUZZ_CHECK(same(back, made));
        }
        FUZZ_CHECK(parseContentLength(QByteArray::number(made.first)) == made.first);
    }

    FUZZ_CHECK(isStrongEntityTag(view) == modelEntityTag(text));
    const auto date = parseHttpDate(view);
    FUZZ_CHECK(date == modelDate(text));
    if (date && text.substr(23, 2) != "60")
        FUZZ_CHECK(printDate(*date) == QByteArray(text.data(), qsizetype(text.size())));
    // A date the input picks (years 0 to 9999), printed as a server does.
    const qint64 lowest = -62167219200LL;     // 0000-01-01 00:00:00
    const qint64 highest = 253402300799LL;    // 9999-12-31 23:59:59
    const qint64 picked = provider.ConsumeIntegralInRange<qint64>(lowest, highest);
    FUZZ_CHECK(parseHttpDate(printDate(picked)) == picked);
    FUZZ_CHECK(isStrongLastModified(printDate(picked), printDate(picked + 60)));
    FUZZ_CHECK(!isStrongLastModified(printDate(picked), printDate(picked + 59)));
    return 0;
}
