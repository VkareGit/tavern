// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the two free-text launch settings: the command
// prefix and the extra environment lines. Both are typed by the user or
// read from a settings file someone else may have edited, and each is
// checked twice: by the settings (src/app/settings.h: checkCommandPrefix,
// splitCommandPrefix, checkEnvironment, environmentEntries), which decide
// what the window and the settings file accept, and by the launch
// (src/launch/launchspec.h: splitCommandPrefix, buildLaunchSpec), which
// decides what starts. The harness holds them to each other:
//
//  - the settings accept a prefix exactly when the launch does, and both
//    split it into the same words, so a prefix the window took never fails
//    at the start and the words shown are the words run;
//  - environment text the settings accept turns into entries the launch
//    accepts, every variable ends up in the game's environment with its
//    value, and none of them is one Tavern sets itself;
//  - the prefix's bytes, read as $USER, are accepted exactly when they are
//    UTF-8 (src/game/gameprofile.h).
//
// Input: a byte that splits the rest into the prefix and the environment
// text (both as UTF-8). Seeds: the prefixes and variables the README and
// the settings tests use ("gamescope -f --", "env 'A B'=1 mangohud",
// MANGOHUD=1).

#include <QProcessEnvironment>
#include <QString>

#include <cstdint>

#include "../check.h"
#include "gameprofile.h"
#include "launchspec.h"
#include "settings.h"

using namespace tavern;

namespace {

const game::GameProfile &profile()
{
    static const game::GameProfile value = [] {
        auto user = game::gameUserFrom(QByteArray("fuzz"), std::nullopt);
        auto made = game::makeGameProfile(QStringLiteral("/nonexistent/tavern-fuzz/game"),
                                          QStringLiteral("/nonexistent/tavern-fuzz/home"), std::move(user).value());
        return std::move(made).value();
    }();
    return value;
}

void prefix(const QString &text)
{
    const bool accepted = app::Settings::checkCommandPrefix(text).ok();
    const auto launched = launch::splitCommandPrefix(text);
    if (accepted != launched.ok())
        std::fprintf(stderr, "settings %s, launch %s: %s\n", accepted ? "accept" : "refuse",
                     launched ? "accepts" : qPrintable(launched.failure().message), qPrintable(text));
    FUZZ_CHECK(accepted == launched.ok());
    if (accepted) {
        const QStringList shown = app::Settings::splitCommandPrefix(text);
        FUZZ_CHECK(shown == *launched);
    }
}

void environment(const QString &text)
{
    if (!app::Settings::checkEnvironment(text).ok())
        return;
    const QStringList entries = app::Settings::environmentEntries(text);
    launch::LaunchSettings settings;
    settings.extraEnvironment = entries;
    const auto spec = launch::buildLaunchSpec(profile(), QProcessEnvironment(), settings, QStringLiteral("/nonexistent/log"));
    if (!spec)
        std::fprintf(stderr, "accepted environment refused by the launch: %s\n", qPrintable(spec.failure().message));
    FUZZ_CHECK(spec.ok());
    for (const QString &entry : entries) {
        const qsizetype equals = entry.indexOf(u'=');
        FUZZ_CHECK(equals > 0);
        const QString name = entry.first(equals);
        FUZZ_CHECK(!launch::managedVariables().contains(name));
        FUZZ_CHECK(spec->environment.contains(name));
        FUZZ_CHECK(spec->environment.value(name) == entry.sliced(equals + 1));
    }
}

} // namespace

// The bytes of $USER, which the token's key is derived from
// (src/game/gameprofile.h): accepted exactly when they are UTF-8, and then
// read as they are, except that QString::fromUtf8 drops a leading byte order
// mark (harmless: Tavern sets USER for the game to the name it read, so the
// key and the game agree).
void userName(QByteArrayView bytes)
{
    const auto user = game::gameUserFrom(bytes.toByteArray(), std::nullopt);
    FUZZ_CHECK(user.ok() == bytes.isValidUtf8());
    if (user) {
        const QByteArrayView read = bytes.startsWith("\xef\xbb\xbf") ? bytes.sliced(3) : bytes;
        FUZZ_CHECK(user.value().name().toUtf8() == read);
    }
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    if (size == 0)
        return 0;
    const std::size_t split = std::size_t(data[0]) * (size - 1) / 255;
    const char *rest = reinterpret_cast<const char *>(data + 1);
    prefix(QString::fromUtf8(rest, qsizetype(split)));
    environment(QString::fromUtf8(rest + split, qsizetype(size - 1 - split)));
    userName(QByteArrayView(rest, qsizetype(split)));
    return 0;
}
