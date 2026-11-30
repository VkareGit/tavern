// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Builders for small hand-made inputs of every format the Unity player
// installer reads: Unity serialized-file headers, cpio odc archives, gzip
// members, xar packages and release API answers. They follow the layouts
// in src/unity/*.h (and the public format documents those headers name), not
// the reader code, so a reader bug does not hide in a matching builder bug.
// Each refusal test starts from a valid input and breaks one thing.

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
};

// One odc header for `name` (namesize counts the zero) and `size` bytes.
QByteArray odcHeader(quint32 mode, quint32 nlink, qint64 nameSize, qint64 fileSize);
// An odc archive of the items, the trailer and zero padding to 512 bytes.
QByteArray cpioOdc(const QList<CpioItem> &items, bool trailer = true);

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

// The TOC XML of a component package holding `payloadLength` bytes with the
// SHA-1 `payloadSha1` (hex) at heap offset 20, right after the TOC checksum.
QByteArray xarTocXml(qint64 payloadLength, const QByteArray &payloadSha1Hex);
// A xar file: header (checksum algorithm `algorithm`), the zlib TOC, the heap
// with the SHA-1 of the compressed TOC first and `heapRest` after it.
QByteArray xarFile(const QByteArray &tocXml, const QByteArray &heapRest, quint32 algorithm = 1);
// A complete package around `payload` (already gzip-compressed cpio).
QByteArray xarPackage(const QByteArray &payload);
// The whole chain for a set of cpio items.
QByteArray playerPackage(const QList<CpioItem> &items);

// A release API answer listing one release with a linux-mono module for
// both macOS architectures.
QByteArray apiAnswer(const QString &version, const QString &url, qint64 size, const QByteArray &md5Raw);

QByteArray sha1Hex(const QByteArray &data);

} // namespace tavern::test
