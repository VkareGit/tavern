# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the xar header and TOC parser; see fuzz_xartoc.cpp.
include(../fuzz.pri)
TARGET = fuzz_xartoc
SOURCES += fuzz_xartoc.cpp
