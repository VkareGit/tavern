# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the encodingtable parser; see fuzz_encodingtable.cpp.
include(../fuzz.pri)
TARGET = fuzz_encodingtable
SOURCES += fuzz_encodingtable.cpp
