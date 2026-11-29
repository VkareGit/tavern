# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for Unity's release API answer; see fuzz_releaseapi.cpp.
include(../parts.pri)
TARGET = fuzz_releaseapi
SOURCES += fuzz_releaseapi.cpp
