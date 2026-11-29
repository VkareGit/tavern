# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the small JSON records read back from a game
# directory; see fuzz_statefiles.cpp.
include(../parts.pri)
TARGET = fuzz_statefiles
SOURCES += fuzz_statefiles.cpp
