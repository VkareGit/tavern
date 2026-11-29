// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the reader of a shared library's exported symbols
// (src/launch/elfexports.h). The launch check reads every installed
// stand-in in Plugins/ with it before each start; the files are Tavern's
// own build, but they sit in a game directory anything may write to.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - every name is non-empty and holds no NUL (it came from a
//    zero-terminated string table);
//  - the number of names is bounded by the image (an Elf64_Sym is 24
//    bytes), so a forged section size cannot make it invent symbols;
//  - reading the same image through a file gives the same answer.
//
// Seeds: the stand-in libraries of a real build (build/stubs/lib), copied
// by bin/fuzz when they are there.

#include <QDir>
#include <QFile>
#include <QTemporaryFile>

#include <cstdint>

#include "../check.h"
#include "elfexports.h"

using namespace tavern;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView image(reinterpret_cast<const char *>(data), qsizetype(size));
    const auto exports = launch::readElfExports(image);
    if (exports) {
        FUZZ_CHECK(quint64(exports->size()) <= size / 24);
        for (const QString &name : *exports) {
            FUZZ_CHECK(!name.isEmpty());
            FUZZ_CHECK(!name.contains(QChar(0)));
        }
    }
    static QTemporaryFile file(QDir::tempPath() + QStringLiteral("/tavern-fuzz-elf-XXXXXX.so"));
    FUZZ_CHECK(file.open());
    FUZZ_CHECK(file.resize(0) && file.seek(0) && file.write(image.data(), image.size()) == image.size() && file.flush());
    const auto fromFile = launch::readElfExportsOfFile(file.fileName());
    FUZZ_CHECK(fromFile.ok() == exports.ok());
    if (exports)
        FUZZ_CHECK(*fromFile == *exports);
    return 0;
}
