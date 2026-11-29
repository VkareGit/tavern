// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A streaming reader for cpio archives in the POSIX "odc" format (portable
// ASCII, magic "070707"), the format of the Unity package's Payload once it
// is inflated. Written from behaviour card doc-5 ("Karta: odtwarzacz
// Unity"), fact F3, and the measured payload of 6000.3.11f1 (545 entries
// with the trailer, 516 regular files, 28 directories, no links, 508 zero
// bytes after the trailer); public sources: POSIX.1-2008, pax, "cpio
// Interchange Format",
// https://pubs.opengroup.org/onlinepubs/9699919799/utilities/pax.html#tag_20_92_13_07,
// and libarchive's cpio(5),
// https://man.freebsd.org/cgi/man.cgi?query=cpio&sektion=5 (the other
// variants and their magics).
//
// An odc entry is a 76-byte header of octal ASCII fields
//
//   magic 6, dev 6, ino 6, mode 6, uid 6, gid 6, nlink 6, rdev 6,
//   mtime 11, namesize 6, filesize 11
//
// followed by the name (namesize bytes, the last one zero) and filesize
// bytes of data, with no padding. The entry named "TRAILER!!!" ends the
// archive; only zero bytes (block padding) may follow it.
//
// Which variant it is is settled on the bytes: the first six bytes must be
// "070707". The "newc" variants ("070701", "070702") and the old binary
// format (0x71c7 in either byte order) are recognised and refused as
// Unsupported, everything else is Malformed.
//
// Limits: entry count, name length, total data size, padding after the
// trailer. A name that is absolute, has a ".." or an empty component, or
// holds a zero byte stops the whole archive, even for an entry the caller
// skips: such a name has no business in a package, and refusing it keeps
// every name the caller ever sees safe to join to a directory. The reader
// never creates files itself; whether a symlink or device is honoured is the
// sink's choice, and the installer's sink refuses every entry type but
// regular files for the files it wants and ignores the others.
//
// After the first error every later call returns the same error.

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QtGlobal>

#include <optional>

#include "result.h"

namespace tavern::unity {

struct CpioLimits {
    // The real payload: 545 entries, names up to 125 bytes, 219 MB.
    quint64 maxEntries = 20'000;
    qsizetype maxNameBytes = 1024;
    quint64 maxTotalData = quint64(1) << 30;
    qsizetype maxTrailingPadding = qsizetype(1) << 20;
};

inline constexpr qsizetype cpioOdcHeaderSize = 76;

// File type bits of the mode field (the values POSIX gives in <cpio.h>).
inline constexpr quint32 cpioTypeMask = 0170000;
inline constexpr quint32 cpioTypeRegular = 0100000;
inline constexpr quint32 cpioTypeDirectory = 0040000;
inline constexpr quint32 cpioTypeSymlink = 0120000;

struct CpioEntry {
    // The name as stored, without the zero and with a leading "./" removed
    // ("./Variations/x" becomes "Variations/x", "." becomes ""). Only bytes
    // that are valid UTF-8 come through (as QString); anything else is
    // refused.
    QString name;
    quint32 mode = 0;
    quint32 nlink = 0;
    quint64 size = 0;

    bool isRegular() const { return (mode & cpioTypeMask) == cpioTypeRegular; }
};

class CpioSink {
public:
    virtual ~CpioSink() = default;
    // A new entry; true to receive its data, false to have it skipped.
    virtual Result<bool> begin(const CpioEntry &entry) = 0;
    // A piece of the data of the entry begin() accepted.
    virtual Status data(QByteArrayView piece) = 0;
    // The accepted entry's data is complete (also for empty files).
    virtual Status end() = 0;
};

class CpioReader {
public:
    explicit CpioReader(CpioLimits limits = {});

    // Reads `input`; entries and their data go to `sink` as they complete.
    Status feed(QByteArrayView input, CpioSink &sink);
    // All input was given: the trailer must have been read.
    Status finish();

    bool sawTrailer() const { return m_phase == Phase::Padding; }
    // Entries before the trailer.
    quint64 entries() const { return m_entries; }

private:
    enum class Phase { Header, Name, Data, Padding };

    Status step(QByteArrayView input, CpioSink &sink);
    Status parseHeader();
    Status parseName(CpioSink &sink);

    CpioLimits m_limits;
    Phase m_phase = Phase::Header;
    QByteArray m_pending;
    CpioEntry m_entry;
    qsizetype m_nameSize = 0;
    quint64 m_dataLeft = 0;
    bool m_wanted = false;
    quint64 m_entries = 0;
    quint64 m_totalData = 0;
    qsizetype m_padding = 0;
    std::optional<Error> m_failure;
};

// Checks a stored name and returns it in the form CpioEntry::name has.
Result<QString> normaliseCpioName(QByteArrayView stored);

} // namespace tavern::unity
