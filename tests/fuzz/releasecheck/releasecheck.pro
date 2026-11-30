# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the release check's readers; see fuzz_releasecheck.cpp.
# They need only the engine's Result, so the readers are compiled in here
# with the harness's instrumentation instead of coming from tests/fuzz/parts.
include(../fuzz.pri)
include($$TAVERN_ROOT/src/releasecheck/sources.pri)
TARGET = fuzz_releasecheck
SOURCES += fuzz_releasecheck.cpp
