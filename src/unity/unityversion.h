// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Unity version a game was built with, read from the header of one of
// its serialized files. Written from behaviour card doc-5 ("Karta: odtwarzacz
// Unity"), fact F1, measured on
// reference/game/Bin/Hearthstone_Data/globalgamemanagers (format 22, version
// 6000.3.11f1, platform 2); public description of the same header:
// https://github.com/Perfare/AssetStudio/blob/master/AssetStudio/SerializedFile.cs
// (SerializedFileHeader and the reading order after it).
//
// The layout this reader accepts (format 22 and later; all offsets from the
// start of the file, big-endian unless said otherwise):
//
//   8   u32  format version (22 here)
//   16  u8   endianness of the metadata (0: little), then 3 reserved bytes
//   20  u32  metadata size
//   24  u64  file size (must equal the file's real size)
//   32  u64  data offset (must lie inside the file)
//   40  u64  reserved
//   48  the Unity version as ASCII, zero-terminated, at most 64 bytes
//   ... u32 little-endian target platform (2: StandaloneOSX)
//
// Older formats keep the version at offset 20 according to the public
// description, but no Hearthstone file has one, so they are refused as
// Unsupported instead of being read on trust (card doc-5, open questions).
// The game is a macOS build paired with the Linux player (decision 7), so a
// platform other than 2 is refused too.

#include <QByteArrayView>
#include <QString>
#include <QtGlobal>

#include "result.h"

namespace tavern::unity {

struct SerializedHeader {
    quint32 format = 0;
    QString unityVersion;
    quint32 platform = 0;
};

// The platform number of a StandaloneOSX build (Unity's BuildTarget enum).
inline constexpr quint32 platformStandaloneOsx = 2;

// Reads the header from the first bytes of a serialized file (at least the
// first 128 bytes or the whole file if shorter); `fileSize` is the size of
// the whole file, which the header must state.
Result<SerializedHeader> parseSerializedHeader(QByteArrayView head, qint64 fileSize);

// True for a version string Unity uses: "6000.3.11f1", "2022.3.62f1",
// "6000.0.0b16". Digits, dots and one lowercase letter, nothing else, so the
// value is safe to put in a URL query and a file name.
bool isUnityVersion(QStringView text);

// The Unity version the game in `gameDir` needs. The version is read from
// Bin/Hearthstone_Data/globalgamemanagers; the other serialized files that
// carry the same header (globalgamemanagers.assets, resources.assets,
// level0) are read as witnesses when they exist, and any disagreement is a
// Mismatch, since a game whose files name two Unity versions is a broken
// install that no player fits.
Result<QString> requiredUnityVersion(const QString &gameDir);

// Where the game keeps its data, relative to the game directory.
inline constexpr char gameDataDir[] = "Bin/Hearthstone_Data";

} // namespace tavern::unity
