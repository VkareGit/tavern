// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for what Tavern reads of the game's logs and its own
// record of them (src/game/loginlog.h, src/game/gamelogs.h): the game's
// Login.log, which any program could have written, a log.config in the
// game's home, which the user may have written, and Tavern's login record
// in its state directory.
//
// Byte 0 picks the reader; the rest is the file.
//
// Login.log (classifyLoginLog):
//  - any bytes give a verdict, the same every time;
//  - a line saying the game logged in, added at the end, makes it LoggedIn;
//  - a line saying the same token failed again, added at the end, makes it
//    Refused (a later line decides).
//
// log.config (netLogOf, onlyNetLogSections):
//  - only Tavern's exact text is Tavern's (On); anything else is Foreign;
//  - text that passes onlyNetLogSections has no [Login] section, however
//    it is spelled.
//
// The record (parseLoginRecord):
//  - what it accepts, written again and read back, is the same record.
//
// Seeds: tools/make_fuzz_seeds.py gamelogs (the game's own lines, as the
// trials with a copy of the game wrote them, and the record's format).

#include <fuzzer/FuzzedDataProvider.h>

#include <cstdint>

#include "../check.h"
#include "gamelogs.h"
#include "loginlog.h"

using namespace tavern;

namespace {

void loginLog(const QByteArray &text)
{
    const game::RunLogin verdict = game::classifyLoginLog(text);
    FUZZ_CHECK(game::classifyLoginLog(text) == verdict);
    FUZZ_CHECK(game::runLoginNamed(game::nameOf(verdict)) == verdict);
    const QByteArray loggedIn = text + "\nI 17:51:22.8 We are now logged in, stopping processing challenges\n";
    FUZZ_CHECK(game::classifyLoginLog(loggedIn) == game::RunLogin::LoggedIn);
    const QByteArray refused = text + "\nI 17:51:22.8 Multiple attempts likely failed with same auth token, clearing authentication data\n";
    FUZZ_CHECK(game::classifyLoginLog(refused) == game::RunLogin::Refused);
}

bool hasLoginSection(const QByteArray &config)
{
    for (QByteArray line : config.split('\n')) {
        line = line.simplified().replace(' ', "").toLower();
        if (line.contains("[login") || line.contains("login]"))
            return true;
    }
    return false;
}

void logConfig(const QByteArray &config)
{
    const game::NetLog state = game::netLogOf(config);
    FUZZ_CHECK((state == game::NetLog::On) == (config == game::netLogConfig()));
    FUZZ_CHECK(state != game::NetLog::Off);
    if (game::onlyNetLogSections(config))
        FUZZ_CHECK(!hasLoginSection(config));
    FUZZ_CHECK(game::onlyNetLogSections(game::netLogConfig()));
}

void record(const QByteArray &bytes)
{
    const auto parsed = game::parseLoginRecord(bytes);
    if (!parsed)
        return;
    const QByteArray again = game::loginRecordBytes(*parsed);
    const auto back = game::parseLoginRecord(again);
    FUZZ_CHECK(back);
    FUZZ_CHECK(back->verdict == parsed->verdict);
    FUZZ_CHECK(back->login == parsed->login);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    if (size == 0)
        return 0;
    const QByteArray rest(reinterpret_cast<const char *>(data + 1), qsizetype(size - 1));
    switch (data[0] % 3) {
    case 0: loginLog(rest); break;
    case 1: logConfig(rest); break;
    default: record(rest); break;
    }
    return 0;
}
