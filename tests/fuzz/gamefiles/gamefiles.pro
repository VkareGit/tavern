# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the game's own key=value files; see fuzz_gamefiles.cpp.
include(../parts.pri)
TARGET = fuzz_gamefiles
SOURCES += fuzz_gamefiles.cpp
