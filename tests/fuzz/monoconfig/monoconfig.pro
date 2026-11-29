# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the dllmap block in Mono's config; see fuzz_monoconfig.cpp.
include(../parts.pri)
TARGET = fuzz_monoconfig
SOURCES += fuzz_monoconfig.cpp
