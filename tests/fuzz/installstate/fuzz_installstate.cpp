// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the install state, <game>/.tavern/install.json
// (src/install/installstate.h). Tavern writes the file, but it reads it back
// from a directory anything may have touched since, and every later command
// (verify, update, the stand-in check) trusts what it says.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - a state that parses survives a rewrite: serializeState of it parses
//    again, and serializing that gives the same bytes (one fixed point, so
//    nothing the parser accepted is lost or changed by a write);
//  - every file entry it accepts is a relative path inside the game
//    directory (no "..", not absolute, not empty) with a known origin;
//  - the bytes Tavern writes for a state are at most a small multiple of
//    what was read (a parser that invents entries would show here).
//
// The seeds are state files in the documented format built from the
// install manifests of the seed builds (the synthetic ones and any
// recording: paths, sizes and MD5s) and, when it is there, the reference
// install's file list (tools/make_fuzz_seeds.py installstate).

#include <cstdint>

#include "../check.h"
#include "installstate.h"

using namespace tavern;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView bytes(reinterpret_cast<const char *>(data), qsizetype(size));
    const auto state = install::parseState(bytes);
    if (!state)
        return 0;
    for (const install::StateFile &file : state->files) {
        FUZZ_CHECK(!file.path.isEmpty());
        FUZZ_CHECK(!file.path.startsWith(u'/'));
        FUZZ_CHECK(!file.path.split(u'/').contains(QStringLiteral("..")));
        FUZZ_CHECK(!install::nameOf(file.origin).isEmpty());
        FUZZ_CHECK(install::originFromName(install::nameOf(file.origin)) == file.origin);
    }
    const QByteArray written = install::serializeState(*state);
    const auto again = install::parseState(written);
    if (!again)
        std::fprintf(stderr, "rewritten state does not parse: %s\n", qPrintable(again.error().message));
    FUZZ_CHECK(again.ok());
    FUZZ_CHECK(install::serializeState(*again) == written);
    FUZZ_CHECK(again->files.size() == state->files.size());
    FUZZ_CHECK(written.size() <= 64 + 4 * bytes.size() + 256 * state->files.size());
    return 0;
}
