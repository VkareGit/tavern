// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where the running program really is. Written from proc(5): the link
// /proc/self/exe names the executable file itself, whatever name it was
// started through. Qt's applicationDirPath() answers with the directory of
// the name used, so a start through the /usr/bin/tavern symbolic link gave
// /usr/bin, and the files installed next to the program were not found.

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <climits>
#include <unistd.h>

namespace tavern {

// The directory of the executable file, symbolic links resolved. Falls back
// to Qt's answer (canonical) where /proc is not mounted.
inline QString programDirectory()
{
    char buffer[PATH_MAX];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    if (length > 0)
        return QFileInfo(QFile::decodeName(QByteArray(buffer, length))).absolutePath();
    const QString canonical = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    return canonical.isEmpty() ? QCoreApplication::applicationDirPath() : QFileInfo(canonical).absolutePath();
}

} // namespace tavern
