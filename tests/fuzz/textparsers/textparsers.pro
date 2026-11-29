# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the patch-service tables and the config files; see
# fuzz_textparsers.cpp.
include(../fuzz.pri)
TARGET = fuzz_textparsers
SOURCES += fuzz_textparsers.cpp
