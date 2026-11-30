// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// BLTE objects for the synthetic builds, laid out by an encoding
// specification (ESpec) the way Blizzard's encoder lays out the objects of
// a real build. Written from https://wowdev.wiki/BLTE (the container: magic,
// header size, table format 0x0f, 24-byte chunk records, 'N' and 'Z'
// chunks) and https://wowdev.wiki/TACT#Encoding_Specification_(ESpec) (the
// block grammar), not from the engine's decoder.
//
// The subset of the grammar written here is the one Hearthstone's data uses
// (the ESpec strings of its encoding table): "b:" followed by one block or
// a braced list of blocks, each
//
//   <size>=<mode>          one chunk of that many bytes
//   <size>*<count>=<mode>  `count` chunks of that size
//   <size>*=<mode>         chunks of that size up to the end
//   *=<mode>               the rest in one chunk
//
// with sizes in bytes or with a K or M suffix (KiB, MiB) and modes n
// (stored) or z (zlib, with an optional ":<level>", which only names the
// level a real encoder used). Every object gets a chunk table, as every
// object of the recorded build has.

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QString>

#include <optional>

#include "md5.h"

namespace tavern::test {

struct BlteBlock {
    // Bytes per chunk; -1 for "the rest".
    qint64 size = -1;
    // How many chunks of `size`; 1 for a single one, -1 for "up to the end".
    qint64 count = 1;
    char mode = 'N';
};

// The blocks of an ESpec, or nullopt when it is outside the subset above.
std::optional<QList<BlteBlock>> parseEspec(QByteArrayView espec);

struct BlteEncoded {
    QByteArray object;
    Md5 encodingKey{};
    // The mode of every chunk, in order ("NZZ").
    QString modes;
};

// `content` as a BLTE object laid out by `espec`. A content shorter than
// the blocks ends in the block it ends in; content left after the last
// block that has a fixed size is an error (qFatal: the generator's own
// mistake). An empty content is one empty chunk of the first block's mode.
BlteEncoded encodeBlte(QByteArrayView content, QByteArrayView espec);

// An ESpec that describes exactly the chunks of an object: runs of equal
// chunks folded into "<size>*<count>", the last chunk as "*", in braces.
QByteArray especOfChunks(const QList<QPair<qint64, char>> &chunks);

} // namespace tavern::test
