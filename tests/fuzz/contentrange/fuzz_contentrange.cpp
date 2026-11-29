// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the two response headers a ranged download trusts
// (src/net/contentrange.h): Content-Length and Content-Range.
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
// The seeds are the Content-Range values bin/record-fixtures saved with the
// recorded ranges (fixtures/ngdp/*/index.json) and hand-written edge cases.

#include <QByteArray>
#include <QByteArrayView>

#include <charconv>
#include <cstdint>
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
    return 0;
}
