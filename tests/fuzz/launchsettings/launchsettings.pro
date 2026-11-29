# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the command prefix and the extra environment; see
# fuzz_launchsettings.cpp.
include(../parts.pri)
TARGET = fuzz_launchsettings
SOURCES += fuzz_launchsettings.cpp
