// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for Tavern's dllmap block in Mono's config
// (src/unity/monoconfig.h). The config comes out of Unity's package; the
// block is added by the stand-in installer and taken out again by the
// player check, so the two must be exact inverses.
//
// Input: a byte for the number of dllmap lines, the lines (cut to the
// characters a dllmap line uses), then the config.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - the header's promise: for a config without a block whose
//    <configuration> start tag is not followed by a space or tab, taking
//    the block out of the config with the block gives the config back,
//    byte for byte;
//  - the lines read out of the block are the lines put in (trimmed, empty
//    ones dropped);
//  - for such a config, adding the block twice gives the same text as
//    adding it once (the old block is replaced, never doubled);
//  - taking the block out leaves no begin marker behind.
//
// Seeds: Mono's config from the Unity player package
// (reference/unity-player/*/.../etc/mono/config) and the installed one with
// the block (build/launch-evidence), copied by bin/fuzz.

#include <QStringList>

#include <fuzzer/FuzzedDataProvider.h>

#include <cstdint>

#include "../check.h"
#include "monoconfig.h"

using namespace tavern::unity;

namespace {

bool lineByte(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '<' || c == '>'
           || c == '/' || c == '=' || c == '"' || c == '.' || c == '_' || c == '-';
}

// The character after the start tag's ">", as withDllmapBlock finds the tag.
char afterStartTag(const QByteArray &config)
{
    qsizetype at = 0;
    for (;;) {
        at = config.indexOf("<configuration", at);
        if (at < 0)
            return '\0';
        const qsizetype after = at + 14;
        const char next = after < config.size() ? config.at(after) : '\0';
        if (!(std::isalnum(static_cast<unsigned char>(next)) || next == '_'))
            break;
        at = after;
    }
    const qsizetype close = config.indexOf('>', at);
    return close >= 0 && close + 1 < config.size() ? config.at(close + 1) : '\0';
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    FuzzedDataProvider input(data, size);
    QStringList lines;
    const int count = input.ConsumeIntegralInRange<int>(0, 6);
    for (int i = 0; i < count; ++i) {
        QByteArray line;
        for (const char c : input.ConsumeBytes<char>(input.ConsumeIntegralInRange<std::size_t>(0, 80)))
            if (lineByte(c))
                line += c;
        lines.append(QString::fromLatin1(line));
    }
    const std::vector<char> rest = input.ConsumeRemainingBytes<char>();
    const QByteArray config(rest.data(), qsizetype(rest.size()));

    const auto without = withoutDllmapBlock(config);
    if (without)
        FUZZ_CHECK(!without->contains(dllmapBegin));
    dllmapBlockLines(config);

    const auto with = withDllmapBlock(config, lines);
    if (!with)
        return 0;
    QStringList expected;
    for (const QString &line : lines)
        if (!line.trimmed().isEmpty())
            expected.append(line.trimmed());
    const auto read = dllmapBlockLines(*with);
    FUZZ_CHECK(read && *read == expected);
    const auto back = withoutDllmapBlock(*with);
    FUZZ_CHECK(back.has_value());
    if (!config.contains(dllmapBegin) && !config.contains(dllmapEnd)) {
        const char next = afterStartTag(config);
        if (next != ' ' && next != '\t') {
            FUZZ_CHECK(*back == config);
            const auto twice = withDllmapBlock(*with, lines);
            FUZZ_CHECK(twice && *twice == *with);
        }
    }
    return 0;
}
