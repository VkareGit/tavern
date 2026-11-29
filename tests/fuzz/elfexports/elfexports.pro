# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the ELF export reader; see fuzz_elfexports.cpp.
include(../parts.pri)
TARGET = fuzz_elfexports
SOURCES += fuzz_elfexports.cpp
