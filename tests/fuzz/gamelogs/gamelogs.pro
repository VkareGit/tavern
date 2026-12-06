# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the game's logs Tavern reads; see fuzz_gamelogs.cpp.
include(../parts.pri)
TARGET = fuzz_gamelogs
SOURCES += fuzz_gamelogs.cpp
