// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The symbols a shared library exports, read from its dynamic symbol table.
// Written from the System V ABI's ELF chapter (ELF header, section header
// table, SHT_DYNSYM and its linked string table, Elf64_Sym; binding and
// visibility); https://refspecs.linuxfoundation.org/elf/gabi4+/contents.html
// and elf(5).
//
// The launch check uses it to prove that each installed stand-in really
// exports every function the game imports from the module it replaces:
// Mono resolves a P/Invoke with dlsym at the first call (seen with
// MONO_LOG_LEVEL=debug MONO_LOG_MASK=dll in our trials with a copy of the game),
// so a missing export is an EntryPointNotFoundException in the middle of a
// game, not an error at start. Only 64-bit little-endian files are read,
// the only kind the stand-in build produces.

#include <QByteArrayView>
#include <QSet>
#include <QString>

#include "result.h"

namespace tavern::launch {

// Names of the defined symbols with global or weak binding and default or
// protected visibility: the ones dlsym can find from outside. A symbol with
// an empty name is left out.
Result<QSet<QString>> readElfExports(QByteArrayView image);

// The same for a file; Io when it cannot be read.
Result<QSet<QString>> readElfExportsOfFile(const QString &path);

} // namespace tavern::launch
