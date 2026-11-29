// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the two Key=Value files of the game that Tavern
// edits while keeping everything else in them: client.config in the game
// directory (src/game/clientconfig.h; the user may add lines) and the game's
// options.txt (src/game/gameoptions.h; the game itself rewrites it).
//
// Input: one byte picks the region, one the locale, one the option key (one
// of the keys Tavern writes, or a key taken from the input), then a value
// and the existing file's bytes.
//
// client.config, for a locale the game knows:
//  - the text starts with Tavern's four lines, and no later line has one of
//    their keys;
//  - every other non-blank line of the old file is kept, in its order,
//    without the carriage returns before its line end;
//  - regenerating the result changes nothing (a second start writes the
//    same file).
//
// options.txt:
//  - after setting a key, the value the game reads for it (the last line of
//    that key) is the value set; after removing it, there is none;
//  - every line of another key is kept, in its order;
//  - applying the same change again changes nothing.
//
// Seeds: reference/game/client.config (the earlier launcher's file) and the
// options.txt the game wrote in a real run (build/launch-evidence), copied
// by bin/fuzz, with user lines added.

#include <QByteArrayList>

#include <fuzzer/FuzzedDataProvider.h>

#include <cstdint>

#include "../check.h"
#include "clientconfig.h"
#include "gameoptions.h"
#include "keyvaluelines.h"

using namespace tavern;

namespace {

bool hasExactKey(QByteArrayView line, QByteArrayView key)
{
    const auto found = game::keyOf(line);
    return found && *found == key;
}

QByteArrayList linesWithout(QByteArrayView text, QByteArrayView key)
{
    QByteArrayList kept;
    for (const QByteArray &line : game::splitLines(text))
        if (!hasExactKey(line, key))
            kept.append(line);
    return kept;
}

bool isValueByte(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-';
}

void clientConfig(FuzzedDataProvider &input, const QByteArray &existing)
{
    const game::Region regions[] = {game::Region::Eu, game::Region::Us, game::Region::Kr};
    const game::Region region = regions[input.ConsumeIntegralInRange<int>(0, 2)];
    const QStringList &locales = game::knownLocales();
    const int pick = input.ConsumeIntegralInRange<int>(0, int(locales.size()));
    const QString locale = pick < locales.size() ? locales.at(pick) : QStringLiteral("xxXX");
    const auto text = game::clientConfigText(region, locale, existing);
    if (pick == locales.size()) {
        FUZZ_CHECK(!text);
        return;
    }
    FUZZ_CHECK(text.ok());
    const QByteArrayList lines = game::splitLines(text.value());
    const QByteArrayList managed = {"Aurora.ClientCheck=false", "Aurora.Env.Override=1",
                                    "Aurora.Env=" + game::hostOf(region).toLatin1(), "Localization.Locale=" + locale.toLatin1()};
    FUZZ_CHECK(lines.size() >= 4 && lines.mid(0, 4) == managed);
    QByteArrayList kept;
    for (const QByteArray &line : game::splitLines(existing)) {
        bool isManaged = false;
        for (const char *key : {"Aurora.ClientCheck", "Aurora.Env.Override", "Aurora.Env", "Localization.Locale"})
            isManaged = isManaged || game::hasKey(line, QByteArrayView(key));
        QByteArray copy = line;
        while (copy.endsWith('\r'))
            copy.chop(1);
        if (!line.trimmed().isEmpty() && !isManaged)
            kept.append(copy);
    }
    FUZZ_CHECK(lines.mid(4) == kept);
    const auto again = game::clientConfigText(region, locale, text.value());
    FUZZ_CHECK(again.ok() && again.value() == text.value());
}

void options(FuzzedDataProvider &input, const QByteArray &existingBytes)
{
    const auto keys = game::gameOptionKeys();
    const auto pick = input.ConsumeIntegralInRange<std::size_t>(0, keys.size());
    QByteArray key;
    if (pick < keys.size()) {
        key = keys[pick].key.toByteArray();
    } else {
        for (const char c : input.ConsumeBytes<char>(input.ConsumeIntegralInRange<std::size_t>(1, 24)))
            if (isValueByte(c))
                key += c;
    }
    std::optional<QByteArray> value;
    if (input.ConsumeBool()) {
        value = QByteArray();
        for (const char c : input.ConsumeBytes<char>(input.ConsumeIntegralInRange<std::size_t>(1, 8)))
            if (isValueByte(c))
                *value += c;
        if (value->isEmpty())
            *value = "1";
    }
    if (key.isEmpty())
        return;
    const std::optional<QByteArray> existing = input.ConsumeBool() ? std::optional<QByteArray>(existingBytes) : std::nullopt;
    const QList<QPair<QByteArray, std::optional<QByteArray>>> changes{{key, value}};
    const auto changed = game::optionsWithValues(existing, changes);
    const QByteArray result = changed ? *changed : existing.value_or(QByteArray());
    FUZZ_CHECK(game::optionValue(result, key) == value);
    FUZZ_CHECK(linesWithout(result, key) == linesWithout(existing.value_or(QByteArray()), key));
    FUZZ_CHECK(!game::optionsWithValues(result, changes));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    FuzzedDataProvider input(data, size);
    const std::uint8_t settings = input.ConsumeIntegral<std::uint8_t>();
    FuzzedDataProvider choices(data, std::min<std::size_t>(size, 48));
    const std::size_t skip = std::min<std::size_t>(size, 1 + (settings & 0x1f));
    const QByteArray existing(reinterpret_cast<const char *>(data + skip), qsizetype(size - skip));
    clientConfig(choices, existing);
    options(choices, existing);
    return 0;
}
