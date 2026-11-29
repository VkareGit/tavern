# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the managed-assembly import reader; see fuzz_managedimports.cpp.
include(../parts.pri)
TARGET = fuzz_managedimports
SOURCES += fuzz_managedimports.cpp
