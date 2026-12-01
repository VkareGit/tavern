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
// only what that check and the stand-in installer need: module and entry
// point of each ImplMap row, the managed method's name for messages, and
// the shape of the method's return type (II.23.2.1 MethodDefSig, II.23.2.11
// RetType, II.23.1.16 element types, II.23.2.8 TypeDefOrRefOrSpecEncoded),
// which decides whether a function the stand-ins lack can get Tavern's
// default answer (standins.h). The Python tool remains the full listing with
// signatures that the stand-in generator uses. The tests compare both on all
// DLLs of the reference install.
//
// Every offset and length comes from the file, so every read is bounds
// checked and any inconsistency is a Malformed error naming what broke.

#include <QByteArrayView>
#include <QString>

#include <vector>

#include "result.h"

namespace tavern::launch {

// What a function returns, as far as the register it comes back in goes
// (System V AMD64 ABI 3.2.3): nothing, an integer-class value in RAX (every
// integer, bool, char and enum), a float or double in XMM0, a pointer in RAX
// (string, class, array, delegate, pointer, byref), or a value type that
// is not an enum (a struct returned by value, whose layout this reader does
// not work out). Unknown: a generic parameter or a signature it cannot read.
enum class ReturnShape { Void, Integer, Float, Pointer, Struct, Unknown };

// "void", "integer", "float", "pointer", "struct", "unknown".
QString nameOf(ReturnShape shape);

struct NativeImport {
    // The ModuleRef name as written in [DllImport] ("CoreFoundation.so",
    // "/System/Library/Frameworks/Security.framework/Security", "libc").
    QString module;
    // The ImplMap import name: the symbol Mono looks up.
    QString entryPoint;
    // The name of the managed method that carries the import.
    QString method;
    ReturnShape returns = ReturnShape::Unknown;
    // For a value type defined in another assembly: its "Namespace.Name"
    // (just "Name" for a nested type), resolved by readManagedDirectory
    // against the enums of every assembly read; empty otherwise.
    QString valueType{};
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
// the file name in the message. A return of a value type another assembly
// defines is an Integer when one of the assemblies read defines an enum of
// that name, a Struct otherwise (and so stays a Struct when the defining
// assembly is not among them).
Result<std::vector<AssemblyImports>> readManagedDirectory(const QString &managedDir);

} // namespace tavern::launch
