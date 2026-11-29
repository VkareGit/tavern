# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the byte reader; see fuzz_bytereader.cpp.
include(../fuzz.pri)
TARGET = fuzz_bytereader
SOURCES += fuzz_bytereader.cpp
