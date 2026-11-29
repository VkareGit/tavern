// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The xar container a macOS installer package (.pkg) is. Written from
// behaviour card doc-5 ("Karta: odtwarzacz Unity"), fact F3, measured on
// UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg; public source:
// https://github.com/mackyle/xar/wiki/xarformat (header, table of contents,
// heap).
//
// A xar file is three regions:
//
//   header  28 bytes or more, big-endian: magic "xar!", u16 header size,
//           u16 version (1), u64 compressed TOC length, u64 uncompressed TOC
//           length, u32 checksum algorithm (1: SHA-1)
//   TOC     an XML document, zlib-compressed, right after the header
//   heap    everything after the TOC; every offset in the TOC counts from
//           the heap's first byte
//
// The TOC's own <checksum> points into the heap at the SHA-1 of the
// compressed TOC bytes, so the table of contents can be trusted before
// anything it points to is read. Each <file> carries a <data> element with
// the offset and length of its bytes in the heap, the encoding they are
// stored with and SHA-1 sums of the stored and the extracted bytes.
//
// What this reader accepts is the profile Unity's packages use: checksum
// algorithm SHA-1 and, for the file that is extracted, encoding
// application/octet-stream (stored as is). Anything else is Unsupported and
// says what it found. The XML may not carry a DTD or entity references (the
// format has no use for them, and refusing them rules out entity expansion).
// Apple's packages repeat <name> two or three times inside one <file>
// (measured); the copies must agree.

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QtGlobal>

#include <optional>
#include <vector>

#include "result.h"

namespace tavern::unity {

inline constexpr qsizetype xarMinHeaderSize = 28;

struct XarLimits {
    // The real package: 4873 compressed, 17062 uncompressed bytes.
    quint64 maxCompressedToc = quint64(1) << 20;
    quint64 maxUncompressedToc = quint64(4) << 20;
    // The real package has 10 <file> elements, nested two deep.
    int maxFiles = 10'000;
    int maxDepth = 32;
    int maxNameBytes = 255;
};

struct XarHeader {
    quint16 headerSize = 0;
    quint16 version = 0;
    quint64 tocCompressed = 0;
    quint64 tocUncompressed = 0;
    quint32 checksumAlgorithm = 0;
};

struct XarChecksum {
    // The style attribute: "sha1", "md5", ...
    QString style;
    // The raw digest (decoded from hex).
    QByteArray digest;
};

struct XarData {
    // Offset into the heap, stored length, extracted size.
    quint64 offset = 0;
    quint64 length = 0;
    quint64 size = 0;
    QString encoding;
    std::optional<XarChecksum> archived;
    std::optional<XarChecksum> extracted;
};

struct XarFile {
    // Slash-separated from the archive's root, e.g. "TargetSupport.pkg.tmp/Payload".
    QString path;
    QString type;
    // Index of the enclosing <file> in XarToc::files, -1 at the top level.
    int parent = -1;
    std::optional<XarData> data;
};

struct XarToc {
    // Where in the heap the TOC's checksum lies, and its style.
    quint64 checksumOffset = 0;
    quint64 checksumSize = 0;
    QString checksumStyle;
    std::vector<XarFile> files;
};

// The fixed header; `head` holds at least the first 28 bytes of the file.
Result<XarHeader> parseXarHeader(QByteArrayView head, const XarLimits &limits = {});

// Inflates the compressed TOC (exactly header.tocCompressed bytes) to exactly
// header.tocUncompressed bytes.
Result<QByteArray> inflateXarToc(QByteArrayView compressed, const XarHeader &header, const XarLimits &limits = {});

// Parses the inflated TOC.
Result<XarToc> parseXarToc(QByteArrayView xml, const XarLimits &limits = {});

// The extracted file of a component package: the one <file> named "Payload"
// whose parent is a top-level directory (doc-5 F3: TargetSupport.pkg.tmp/
// Payload). None is NotFound, several is Ambiguous (a product archive with
// several component packages, which this installer does not need).
Result<XarFile> findComponentPayload(const XarToc &toc);

// Everything from the start of the file up to the heap: header and
// compressed TOC parsed and checked against the TOC checksum, which is read
// from `heapStart` (the bytes at heap offset checksumOffset, checksumSize
// long). For the fuzz harness and the tests, which hold a whole small
// archive in memory.
struct XarArchive {
    XarHeader header;
    XarToc toc;
    // Offset of the heap from the start of the file.
    quint64 heapOffset = 0;
};
Result<XarArchive> parseXarArchive(QByteArrayView file, const XarLimits &limits = {});

// Checks the TOC checksum: `digest` (read from the heap where the TOC says)
// against SHA-1 of `compressedToc`.
Status checkXarTocChecksum(const XarToc &toc, QByteArrayView compressedToc, QByteArrayView digest);

} // namespace tavern::unity
