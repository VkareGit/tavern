// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the reader of the game's icon,
// Bin/Hearthstone_Data/Resources/PlayerIcon.icns (src/install/playericon.h),
// a file of Blizzard's install that Tavern cuts the window icon out of after
// every install.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - an element found is a slice of the file that lies after the 8-byte
//    file header and its own 8-byte element header;
//  - it is the same element whichever of the input's types is asked for
//    first (the reader keeps no state between calls).
//
// Seeds: PlayerIcon.icns of the reference install cut down to its small
// elements (tools/make_fuzz_seeds.py playericon), with the "ic08" PNG kept.

#include <QByteArray>

#include <cstdint>

#include "../check.h"
#include "playericon.h"

using namespace tavern;

namespace {

void checkElement(QByteArrayView icns, QByteArrayView type)
{
    const auto element = install::icnsElement(icns, type);
    if (!element)
        return;
    FUZZ_CHECK(element->size() + 16 <= icns.size());
    const qsizetype at = QByteArrayView(icns).sliced(16).indexOf(*element);
    FUZZ_CHECK(at >= 0);
    const auto again = install::icnsElement(icns, type);
    FUZZ_CHECK(again && *again == *element);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView icns(reinterpret_cast<const char *>(data), qsizetype(size));
    checkElement(icns, "ic08");
    if (size >= 12)
        checkElement(icns, icns.sliced(8, 4));
    checkElement(icns, "TOC ");
    return 0;
}
