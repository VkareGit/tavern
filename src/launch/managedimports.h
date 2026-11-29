// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The native functions the game's managed code imports through P/Invoke,
// read from the .NET metadata of its DLLs. Written from ECMA-335, 6th
// edition, partition II: 25 (the PE file: DOS stub, COFF header, optional
// header, data directory 14 = CLI header, section table), 24.2 (metadata
// root "BSJB", stream headers, the #Strings heap, the #~ stream with its
// HeapSizes, Valid mask and row counts), 24.2.6 (index and coded-index
// sizes) and 22 (the column layout of every table from Module (0x00) to
// ImplMap (0x1C)); https://www.ecma-international.org/publications-and-standards/standards/ecma-335/
//
// Why it exists next to tools/list_native_imports.py: the launch check must
// say whether the installed stand-ins still cover what the game imports,
// and it runs before every start, so it cannot depend on Python. It reads
// only what that check needs (module and entry point of each ImplMap row,
// and the managed method's name for messages); the Python tool remains the
// full listing with signatures that the stand-in generator uses. The tests
// compare both on all 127 DLLs of the reference install.
//
// Every offset and length comes from the file, so every read is bounds
// checked and any inconsistency is a Malformed error naming what broke.

#include <QByteArrayView>
#include <QString>

#include <vector>

#include "result.h"

namespace tavern::launch {

struct NativeImport {
    // The ModuleRef name as written in [DllImport] ("CoreFoundation.so",
    // "/System/Library/Frameworks/Security.framework/Security", "libc").
    QString module;
    // The ImplMap import name: the symbol Mono looks up.
    QString entryPoint;
    // The name of the managed method that carries the import.
    QString method;
};

// The imports of one PE file's metadata, in ImplMap row order. A PE file
// without a CLI header (a native DLL) is Unsupported; a #- (uncompressed)
// table stream is Unsupported too, since no Hearthstone DLL has one. A row
// whose module name or entry point is empty is Malformed.
Result<std::vector<NativeImport>> readNativeImports(QByteArrayView image);

struct AssemblyImports {
    // File name inside the directory, e.g. "System.dll".
    QString assembly;
    std::vector<NativeImport> imports;
};

// Every *.dll in `managedDir` (Bin/Hearthstone_Data/Managed), sorted by
// file name. The first file that cannot be read fails the whole call, with
// the file name in the message.
Result<std::vector<AssemblyImports>> readManagedDirectory(const QString &managedDir);

} // namespace tavern::launch
