// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A small zlib stream writer for the synthetic builds. Written from RFC 1950
// (the zlib wrapper: header, Adler-32) and RFC 1951 (deflate: one final
// block with the fixed Huffman codes of section 3.2.6, literals and
// length/distance pairs found by a greedy search over the last 32 KiB).
//
// It exists so that a synthetic build is the same byte for byte on every
// machine: zlib's own compressor (and zlib-ng in its place on some
// distributions) may produce different streams for the same input, which
// would change every encoding key of a build made with it. Any inflater
// reads these streams; how well they compress does not matter to a test.

#include <QByteArray>
#include <QByteArrayView>

namespace tavern::test {

// A complete zlib stream (RFC 1950) holding `data`.
QByteArray zlibStream(QByteArrayView data);

} // namespace tavern::test
