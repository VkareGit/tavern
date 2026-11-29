# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harness for the Content-Length and Content-Range parsers; see
# fuzz_contentrange.cpp.
include(../parts.pri)
TARGET = fuzz_contentrange
SOURCES += fuzz_contentrange.cpp
