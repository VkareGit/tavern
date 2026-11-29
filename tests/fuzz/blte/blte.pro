# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the BLTE decoder; see fuzz_blte.cpp.
include(../fuzz.pri)
TARGET = fuzz_blte
SOURCES += fuzz_blte.cpp
