// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the Unity version reader (src/unity/unityversion.h):
// the header of the game's serialized files, which decides which Unity
// player Tavern downloads before every install and update.
//
// Input: 8 bytes (little-endian) of the file size the caller reports, then
// the first bytes of the file. The header is also read through files, as
// requiredUnityVersion reads it: the input's head (with its size field set
// to the size written) as globalgamemanagers and, as the witness
// resources.assets, the same head with the byte the input's first size byte
// names flipped.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - an accepted header has a format between 22 and 64, the macOS platform
//    and a version string Unity uses, and that string is the one at offset
//    48 of the head;
//  - requiredUnityVersion answers a version only when every file it read
//    names that same version, and refuses as Mismatch when the witness
//    names another.
//
// Seeds: the first 4 KiB of the four serialized files of the reference
// install with their real sizes (tools/make_fuzz_seeds.py unityversion).

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>

#include <cstdint>
#include <cstring>

#include "../check.h"
#include "unityversion.h"

using namespace tavern;

namespace {

struct Game {
    QTemporaryDir root{QDir::tempPath() + QStringLiteral("/tavern-fuzz-unityversion-XXXXXX")};
    QString data = root.path() + QLatin1Char('/') + QLatin1String(unity::gameDataDir);
    Game() { FUZZ_CHECK(root.isValid() && QDir().mkpath(data)); }
};

void put(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    FUZZ_CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    FUZZ_CHECK(file.write(bytes) == bytes.size());
}

// The head with its declared size (offset 24, big-endian) set to its length.
QByteArray sized(QByteArray head)
{
    if (head.size() >= 32)
        qToBigEndian<quint64>(quint64(head.size()), head.data() + 24);
    return head;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    if (size < 8)
        return 0;
    const qint64 fileSize = qFromLittleEndian<qint64>(data);
    const QByteArray head(reinterpret_cast<const char *>(data + 8), qsizetype(size - 8));

    const auto header = unity::parseSerializedHeader(head, fileSize);
    if (header) {
        FUZZ_CHECK(header->format >= 22 && header->format <= 64);
        FUZZ_CHECK(header->platform == unity::platformStandaloneOsx);
        FUZZ_CHECK(unity::isUnityVersion(header->unityVersion));
        FUZZ_CHECK(head.mid(48).startsWith(header->unityVersion.toLatin1() + '\0'));
    }

    static Game game;
    const QByteArray main = sized(head);
    QByteArray witness = main;
    if (!witness.isEmpty()) {
        const qsizetype at = data[0] % witness.size();
        witness[at] = char(witness.at(at) ^ 0x01);
    }
    put(game.data + QStringLiteral("/globalgamemanagers"), main);
    put(game.data + QStringLiteral("/resources.assets"), witness);
    const auto required = unity::requiredUnityVersion(game.root.path());
    const auto first = unity::parseSerializedHeader(main, main.size());
    const auto second = unity::parseSerializedHeader(witness, witness.size());
    if (required) {
        FUZZ_CHECK(first && first->unityVersion == *required);
        FUZZ_CHECK(second && second->unityVersion == *required);
    } else if (first && second && first->unityVersion != second->unityVersion) {
        FUZZ_CHECK(required.error().kind == ErrorKind::Mismatch);
    }
    return 0;
}
