# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the archiveindex parser; see fuzz_archiveindex.cpp.
include(../fuzz.pri)
TARGET = fuzz_archiveindex
SOURCES += fuzz_archiveindex.cpp
