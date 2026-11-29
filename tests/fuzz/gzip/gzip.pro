# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the streaming gzip decoder; see fuzz_gzip.cpp.
include(../parts.pri)
TARGET = fuzz_gzip
SOURCES += fuzz_gzip.cpp
