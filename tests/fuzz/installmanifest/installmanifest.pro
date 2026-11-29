# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the installmanifest parser; see fuzz_installmanifest.cpp.
include(../fuzz.pri)
TARGET = fuzz_installmanifest
SOURCES += fuzz_installmanifest.cpp
