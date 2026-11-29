# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the install state file; see fuzz_installstate.cpp.
include(../parts.pri)
TARGET = fuzz_installstate
SOURCES += fuzz_installstate.cpp
