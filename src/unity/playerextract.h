// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Takes the six player files (playerfiles.h) out of a downloaded Unity
// module package into a staging directory, in one streaming pass. The
// formats and their sources are in xar.h, gzipstream.h and cpio.h, the files
// in playerfiles.h.
//
// The pass: the xar header and TOC are read and the TOC checked against its
// SHA-1 in the heap; the component's Payload (stored, not compressed by xar)
// is read from the file 1 MiB at a time, each piece is added to the
// Payload's SHA-1, inflated, and the inflated bytes go through the cpio
// reader; the six wanted entries are written to `stagingDir`/<target>, every
// other entry is skipped. Memory stays at a few MiB whatever the package
// size; the 219 MB the payload inflates to are never held.
//
// Only when the whole Payload was read, its SHA-1 equals the TOC's
// extracted-checksum, the gzip trailer and the cpio trailer checked out and
// every one of the six files was found exactly once as a regular file, is
// the result returned. Each written file is then read back and its size and
// MD5 compared with what was streamed, so a short write or a disk error
// cannot pass. Modes come from the cpio header, masked to 0755 (no setuid,
// no group or world write).
//
// On an error the staging directory holds whatever was written so far; the
// caller owns it and removes it.

#include <QString>
#include <QtGlobal>

#include <vector>

#include "cpio.h"
#include "gzipstream.h"
#include "md5.h"
#include "result.h"
#include "xar.h"

namespace tavern::unity {

struct ExtractLimits {
    XarLimits xar{};
    GzipLimits gzip{};
    CpioLimits cpio{};
    // The largest player file is UnityPlayer.so, 40 716 968 bytes.
    quint64 maxFileBytes = quint64(512) * 1024 * 1024;
};

struct ExtractedFile {
    // Relative to the game directory (PlayerFile::target).
    QString target;
    qint64 size = 0;
    Md5 md5{};
    // Permission bits only, e.g. 0755.
    quint32 mode = 0;
};

// Applied to every mode from the payload.
inline constexpr quint32 playerModeMask = 0755;

// The files in the order of playerFiles.
Result<std::vector<ExtractedFile>> extractPlayer(const QString &packagePath, const QString &stagingDir,
                                                 const ExtractLimits &limits = {});
// The same from the package open at `packageFd` (read from its start; the
// descriptor stays open): the bytes a caller verified through it, so a
// package replaced at the name meanwhile cannot supply others. `packagePath` names it in the messages.
Result<std::vector<ExtractedFile>> extractPlayer(int packageFd, const QString &packagePath, const QString &stagingDir,
                                                 const ExtractLimits &limits = {});
// The same into the staging directory open at `stagingFd`: every file and
// directory is made beneath that handle (src/engine/dirhandle.h) and read
// back through it, so a directory swapped in under the staging directory's
// name receives nothing. `stagingDir` names it in the messages.
Result<std::vector<ExtractedFile>> extractPlayerAt(int packageFd, const QString &packagePath, int stagingFd, const QString &stagingDir,
                                                   const ExtractLimits &limits = {});

// MD5 of a file, read in pieces.
Result<Md5> md5OfFile(const QString &path);

} // namespace tavern::unity
