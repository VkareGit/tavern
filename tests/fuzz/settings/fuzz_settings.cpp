// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for Tavern's settings file (src/app/settingsfile.h),
// $XDG_CONFIG_HOME/tavern/settings.json: a file the user may edit by hand.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - a file that can be used survives a rewrite: the object Tavern would
//    write for its values (with the unknown keys and locations kept) reads
//    back as usable, with the same values and the same locations, and so
//    does writing it a second time;
//  - a file that cannot be used says why, naming the file;
//  - every location a usable file names is an absolute path (a relative one
//    would follow the working directory).
//
// The seeds are the settings files the window's tests start from
// (tests/app/states.json and the settings tests) and one written by the
// window for every non-default value.

#include <QJsonDocument>
#include <QJsonObject>

#include <cstdint>

#include "../check.h"
#include "clientconfig.h"
#include "settingsfile.h"

using namespace tavern;

namespace {

const QString path = QStringLiteral("/fuzz/settings.json");

bool sameLocations(const app::Locations &a, const app::Locations &b)
{
    return a.gameDirectory == b.gameDirectory && a.store == b.store && a.gameHome == b.gameHome && a.standIns == b.standIns;
}

void checkLocation(const QString &location)
{
    FUZZ_CHECK(location.isEmpty() || location.startsWith(u'/'));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArray bytes(reinterpret_cast<const char *>(data), qsizetype(size));
    const QStringList &locales = game::knownLocales();
    const app::SettingsFile file = app::parseSettings(bytes, locales, path);
    FUZZ_CHECK(file.exists);
    if (!file.unreadable.isEmpty()) {
        FUZZ_CHECK(file.unreadable.contains(path));
        return 0;
    }
    checkLocation(file.locations.gameDirectory);
    checkLocation(file.locations.store);
    checkLocation(file.locations.gameHome);
    checkLocation(file.locations.standIns);

    const QByteArray written = QJsonDocument(app::settingsObject(file.values, file.raw)).toJson();
    const app::SettingsFile again = app::parseSettings(written, locales, path);
    if (!again.unreadable.isEmpty())
        std::fprintf(stderr, "rewritten file unreadable: %s\n", qPrintable(again.unreadable));
    FUZZ_CHECK(again.unreadable.isEmpty());
    FUZZ_CHECK(again.values == file.values);
    FUZZ_CHECK(sameLocations(again.locations, file.locations));
    // Byte equality of the second write is not asked for: Qt's JSON reader
    // drops a U+FEFF inside a key on some reads and not on others, which
    // renames an unknown key without touching a value Tavern reads.
    const QByteArray twice = QJsonDocument(app::settingsObject(again.values, again.raw)).toJson();
    const app::SettingsFile third = app::parseSettings(twice, locales, path);
    FUZZ_CHECK(third.unreadable.isEmpty() && third.values == file.values && sameLocations(third.locations, file.locations));
    return 0;
}
