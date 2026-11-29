// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the records Tavern reads back from a game directory
// and its side directory before it trusts them:
//
//   <game>/.tavern-stand-ins.json     the stand-in record (launch/standins.h)
//   <game>/.tavern-unity-player.json  the Unity player's marker (unity/ensureplayer.h)
//   <side>/lock                       the lock holder record (launch/installlock.h)
//   <stand-ins>/manifest.json         stubs/stubgen.py's output (launch/standins.h)
//
// They are read through their files, as the commands read them, so the
// harness reaches the readers without a seam in src/: each input is written
// as all four files in a directory of its own under $TMPDIR and read back.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - an accepted stand-in record names at least one library, each a plain
//    file name inside Plugins/ with a size and an MD5, and the dllmap lines
//    it gives are what checkDllmap compares;
//  - an accepted player marker has a version Unity uses and entries with a
//    size that is not negative;
//  - the lock is not held here, so a holder is reported only for a game
//    that still runs: its record must name a positive pid and a game pid
//    that is a process id at all (a value past pid_t would be cut down to
//    another process, or to -1, "every process", when it is checked).
//
// The seeds are the records of a real install made by `tavern install`
// (build/launch-evidence/game) and the manifest of a real stand-in build
// (build/stubs), copied by bin/fuzz when they are there, plus hand-made
// lock records in the format installlock.cpp writes.

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <unistd.h>

#include <cstdint>
#include <limits>

#include "../check.h"
#include "ensureplayer.h"
#include "installlock.h"
#include "md5.h"
#include "standins.h"
#include "unityversion.h"

using namespace tavern;

namespace {

struct Paths {
    QTemporaryDir root{QDir::tempPath() + QStringLiteral("/tavern-fuzz-statefiles-XXXXXX")};
    QString game = root.path() + QStringLiteral("/game");
    QString builtDir = root.path() + QStringLiteral("/built");
    Paths()
    {
        FUZZ_CHECK(root.isValid());
        FUZZ_CHECK(QDir().mkpath(game) && QDir().mkpath(builtDir + QStringLiteral("/lib")));
    }
};

Paths &paths()
{
    static Paths value;
    return value;
}

void put(const QString &path, QByteArrayView bytes)
{
    QFile file(path);
    FUZZ_CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    FUZZ_CHECK(file.write(bytes.data(), bytes.size()) == bytes.size());
}

bool plainFileName(const QString &name)
{
    return !name.isEmpty() && !name.contains(u'/') && name != QStringLiteral(".") && name != QStringLiteral("..");
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView bytes(reinterpret_cast<const char *>(data), qsizetype(size));
    Paths &where = paths();
    const QString lock = launch::lockPathOf(where.game);
    FUZZ_CHECK(!lock.isEmpty());
    QDir().mkpath(QFileInfo(lock).absolutePath());
    put(QDir(where.game).filePath(QLatin1String(launch::standInMarkerName)), bytes);
    put(QDir(where.game).filePath(QLatin1String(unity::playerMarkerName)), bytes);
    put(lock, bytes);
    put(where.builtDir + QStringLiteral("/manifest.json"), bytes);

    if (const auto marker = launch::readStandInMarker(where.game)) {
        FUZZ_CHECK(!marker->libraries.empty());
        for (const launch::StandInLibrary &library : marker->libraries) {
            FUZZ_CHECK(plainFileName(library.file));
            FUZZ_CHECK(library.size >= 0);
            FUZZ_CHECK(md5FromHex(library.md5).has_value());
        }
        [[maybe_unused]] const auto dllmap = launch::checkDllmap(where.game, *marker);
    }
    if (const auto player = unity::readPlayerMarker(where.game)) {
        FUZZ_CHECK(unity::isUnityVersion(player->version));
        for (const unity::ExtractedFile &file : player->files) {
            FUZZ_CHECK(file.size >= 0);
            FUZZ_CHECK(!file.target.split(u'/').contains(QStringLiteral("..")));
        }
        [[maybe_unused]] const auto checked = unity::checkInstalledPlayer(where.game, *player);
    }
    if (const auto holder = launch::currentLockHolder(where.game)) {
        FUZZ_CHECK(holder->pid > 0);
        FUZZ_CHECK(holder->gamePid > 0 && holder->gamePid <= std::numeric_limits<pid_t>::max());
    }
    if (const auto built = launch::readBuiltStandIns(where.builtDir)) {
        for (const launch::StandInLibrary &library : built->libraries)
            FUZZ_CHECK(plainFileName(library.file));
    }
    return 0;
}
