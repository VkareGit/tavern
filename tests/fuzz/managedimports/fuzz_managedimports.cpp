// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the reader of the native functions the game's
// managed code imports (src/launch/managedimports.h). It reads every DLL of
// Bin/Hearthstone_Data/Managed before each start of the game, and those
// files come from Blizzard's CDN.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - the result does not depend on anything but the bytes: reading the same
//    image twice gives the same imports;
//  - the number of imports is bounded by the image (an ImplMap row takes at
//    least 8 bytes), so a forged row count cannot make it invent rows;
//  - every import has a module name and an entry point (an ImplMap row
//    without them would be an import Mono could never resolve; the reader
//    refuses such a row as Malformed).
//
// The second implementation, tools/list_native_imports.py, is compared with
// this one on all 127 DLLs of the reference install by tests/launch
// (importsMatchThePythonListing); it is not run here, since starting Python for
// every input would leave the fuzzer a few runs a second.
//
// Seeds: the smallest DLLs of the reference install that import native
// functions (bin/fuzz picks them from reference/game when it is there).

#include <QByteArrayView>

#include <cstdint>

#include "../check.h"
#include "managedimports.h"

using namespace tavern;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView image(reinterpret_cast<const char *>(data), qsizetype(size));
    const auto imports = launch::readNativeImports(image);
    const auto again = launch::readNativeImports(image);
    FUZZ_CHECK(imports.ok() == again.ok());
    if (!imports)
        return 0;
    FUZZ_CHECK(imports->size() == again->size());
    FUZZ_CHECK(imports->size() <= size / 8);
    for (std::size_t i = 0; i < imports->size(); ++i) {
        const launch::NativeImport &one = (*imports)[i];
        FUZZ_CHECK(one.module == (*again)[i].module && one.entryPoint == (*again)[i].entryPoint && one.method == (*again)[i].method);
        FUZZ_CHECK(!one.module.isEmpty());
        FUZZ_CHECK(!one.entryPoint.isEmpty());
    }
    return 0;
}
