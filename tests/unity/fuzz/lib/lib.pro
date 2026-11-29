# SPDX-License-Identifier: GPL-3.0-or-later
# The offline sources of src/unity and the engine's byte reader and MD5,
# built with the fuzzer's coverage instrumentation and the sanitizers.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/unity/parsers.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavern-fuzz-unity
QT = core

HEADERS += $$TAVERN_ROOT/src/engine/bytereader.h $$TAVERN_ROOT/src/engine/md5.h
SOURCES += $$TAVERN_ROOT/src/engine/bytereader.cpp $$TAVERN_ROOT/src/engine/md5.cpp

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion
FUZZ_FLAGS = -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
