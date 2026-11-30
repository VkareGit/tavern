// SPDX-License-Identifier: GPL-3.0-or-later
// tavern-unity-samples OUT_DIR
//
// Writes the pieces of a Unity player package as tests/unity/testpackages.h
// generates them, under the names Unity's recorded excerpts have in the
// recordings directory (tests/fixtures.h, tests/unity/record-excerpts), so
// the fuzz seeds are cut the same way from either (tools/make_fuzz_seeds.py):
//
//   release-api.json  a release API answer naming the package
//   xar-head.bin      the package's header, compressed TOC and TOC checksum
//   xar-toc.xml       its table of contents
//   cpio-head.cpio    the head of a payload (payloadHead()), with its trailer
//   player.cpio       the six player files and the entries around them,
//                     with short contents
//
// The same bytes on every run and every machine.

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QList>
#include <QString>

#include <cstdio>

#include "testpackages.h"

using namespace tavern::test;

namespace {

bool write(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(bytes) != bytes.size()) {
        std::fprintf(stderr, "tavern-unity-samples: cannot write %s\n", qPrintable(path));
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    if (arguments.size() != 2) {
        std::fprintf(stderr, "usage: tavern-unity-samples OUT_DIR\n");
        return 2;
    }
    const QDir out(arguments[1]);
    if (!QDir().mkpath(out.path())) {
        std::fprintf(stderr, "tavern-unity-samples: cannot create %s\n", qPrintable(out.path()));
        return 1;
    }
    const UnityPackage package = unityPackage(gzipOf(payloadHead()));
    // The player files with contents short enough for a seed.
    QList<CpioItem> player = playerItems("seed");
    for (CpioItem &item : player)
        item.data.truncate(200);
    const QByteArray api = apiAnswer(QStringLiteral("6000.3.11f1"),
                                     QStringLiteral("https://download.unity3d.com/download_unity/0123456789ab/MacEditorTargetInstaller/"
                                                    "UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg"),
                                     package.file.size(), QCryptographicHash::hash(package.file, QCryptographicHash::Md5));
    const bool written = write(out.filePath(QStringLiteral("release-api.json")), api)
        && write(out.filePath(QStringLiteral("xar-head.bin")), package.head)
        && write(out.filePath(QStringLiteral("xar-toc.xml")), package.tocXml)
        && write(out.filePath(QStringLiteral("cpio-head.cpio")), payloadHead())
        && write(out.filePath(QStringLiteral("player.cpio")), cpioOdc(player));
    return written ? 0 : 1;
}
