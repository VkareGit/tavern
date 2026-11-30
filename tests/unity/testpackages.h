// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Builders for small hand-made inputs of every format the Unity player
// installer reads: Unity serialized-file headers, cpio odc archives, gzip
// members, xar packages and release API answers. They follow the layouts
// in src/unity/*.h (and the public format documents those headers name), not
// the reader code, so a reader bug does not hide in a matching builder bug.
// Each refusal test starts from a valid input and breaks one thing.
//
// The package, its table of contents, the head of its payload and the API
// answer are generated in the shape of Unity's real ones (element order,
// repeated names, signature blocks, the entries around the player files,
// the JSON fields and nesting), as measured on the package of 6000.3.11f1;
// every name, number and byte in them is made up here. The real excerpts
// are not part of the repository: tests/unity/record-excerpts fetches them
// into the recordings directory (tests/fixtures.h), and the tests that hold
// their hand-checked numbers skip without them. Everything else, the fuzz
// seeds included (tests/unity/samples), runs on what is generated here and
// checks the numbers the generator declares.

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>

namespace tavern::test {

// The first bytes of a serialized file, format 22 layout (src/unity/unityversion.h), padded
// to `fileSize` bytes (at least the header).
QByteArray serializedFile(const QByteArray &version, qint64 fileSize = 256, quint32 format = 22, quint32 platform = 2,
                          quint8 endianness = 0, qint64 declaredSize = -1);

// Writes Bin/Hearthstone_Data/globalgamemanagers (and level0 as a witness)
// naming `version` into `gameDir`.
bool writeGameVersion(const QString &gameDir, const QByteArray &version);

struct CpioItem {
    QByteArray name;
    quint32 mode = 0100644;
    QByteArray data{};
    quint32 nlink = 1;
    // The fields no reader decision depends on, written as given.
    quint32 ino = 42;
    quint64 mtime = 015151675640;
    quint32 uid = 0;
    quint32 gid = 0;
};

// One odc header for `name` (namesize counts the zero) and `size` bytes.
QByteArray odcHeader(quint32 mode, quint32 nlink, qint64 nameSize, qint64 fileSize);
// An odc archive of the items, the trailer and zero padding to 512 bytes.
// The trailer is written as the real payload's is: inode = number of
// entries, mode and mtime 0.
QByteArray cpioOdc(const QList<CpioItem> &items, bool trailer = true);

// The head of a payload in the real one's shape: the root ".", a metadata
// file ("./modules.asset"), "./Tools" and "./Tools/Pram" with the real
// entries' modes and link counts, then entries a reader must pass through
// or hand on as they are: a set-uid program, read-only and private files,
// an empty file, a sticky directory, a symlink, two hard links to one
// inode, a FIFO, files owned by uid 501 gid 20, and names of about 200
// and 900 bytes. Every name is relative with "./" as in the real payload.
QList<CpioItem> payloadHeadItems();
// The same, as an odc archive with the trailer: 13 824 bytes, so it is also
// a fuzz seed under the harnesses' 32 KiB input cap.
QByteArray payloadHead();

// The six player files under "./Variations/linux64_player_nondevelopment_mono/"
// with contents that name `tag`, plus the entries a real payload has around
// them that must not be extracted: directories, a Managed dll, the
// development variant under the same file names, a debug file and a symlink.
QList<CpioItem> playerItems(const QByteArray &tag);
// The content playerItems gives the player file at index i (playerFiles order).
QByteArray playerContent(const QByteArray &tag, int index);

// A gzip member (RFC 1952) of `data`: the header is written here, the body is
// raw deflate from zlib. `flags` adds FEXTRA/FNAME/FCOMMENT/FHCRC fields.
QByteArray gzipOf(const QByteArray &data, quint8 flags = 0);
QByteArray zlibOf(const QByteArray &data);

// A compact TOC XML of a component package holding `payloadLength` bytes with the
// SHA-1 `payloadSha1` (hex) at heap offset 20, right after the TOC checksum;
// the refusal tests edit its text.
QByteArray xarTocXml(qint64 payloadLength, const QByteArray &payloadSha1Hex);
// A xar file: header (checksum algorithm `algorithm`), the zlib TOC, the heap
// with the SHA-1 of the compressed TOC first and `heapRest` after it.
QByteArray xarFile(const QByteArray &tocXml, const QByteArray &heapRest, quint32 algorithm = 1);

// A package in the real one's shape and what the generator put in it, for
// the tests to compare with what the readers find. The TOC has ten <file>
// elements in the real order and nesting (a top-level file, Distribution,
// a Resources directory with two files, the component directory
// TargetSupport.pkg.tmp with Bom, Payload, Scripts and PackageInfo), each
// with the metadata elements the reader skips (FinderCreateTime, times,
// owner, mode, inode) and <name> repeated two or three times; before them
// a <signature> and an <x-signature> block with <offset>, <size> and three
// made-up base64 certificates each, which the reader must skip without
// taking their offsets for the TOC checksum's. The heap holds the TOC
// checksum, 256 and 1024 made-up signature bytes, then every file's bytes
// (zlib for "application/x-gzip", as xar stores it, stored as is
// otherwise) with right SHA-1 sums.
struct UnityPackage {
    // The whole .pkg.
    QByteArray file;
    QByteArray tocXml;
    // Header, compressed TOC and the TOC checksum: everything up to the
    // first heap byte after the checksum (what the real xar-head.bin is).
    QByteArray head;
    quint64 tocCompressed = 0;
    quint64 tocUncompressed = 0;
    // Offset of the heap from the start of the file.
    quint64 heapOffset = 0;
    // <file> elements in the TOC.
    int tocFiles = 0;
    QString payloadPath;
    // The Payload's heap offset, its bytes and their SHA-1 (raw).
    quint64 payloadOffset = 0;
    QByteArray payload;
    QByteArray payloadSha1;
};
UnityPackage unityPackage(const QByteArray &payload);

// A complete package around `payload` (already gzip-compressed cpio):
// unityPackage(payload).file.
QByteArray xarPackage(const QByteArray &payload);
// The whole chain for a set of cpio items.
QByteArray playerPackage(const QList<CpioItem> &items);

// A release API answer in the real one's shape: {offset, limit, total,
// results} with one release (version, releaseDate, releaseNotes,
// downloads, skuFamily, recommended, unityHubDeepLink, shortRevision
// `revision`, thirdPartyNotices, stream). Its downloads are the Linux
// editor (TAR_XZ, no linux-mono module), the macOS editor for ARM64 and
// X86_64 (PKG, each with a linux-mono module naming `url`, `size` and the
// MD5 `md5Raw`) and the Windows editor for both (EXE, with a linux-mono
// module of their own .exe). Every module carries the real fields, and one
// has two sub-modules.
QByteArray apiAnswer(const QString &version, const QString &url, qint64 size, const QByteArray &md5Raw,
                     const QString &revision = QStringLiteral("0123456789ab"));

QByteArray sha1Hex(const QByteArray &data);

} // namespace tavern::test
