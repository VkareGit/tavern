# The libFuzzer harness for the byte reader. It is not part of tavern.pro
# because it needs clang (bin/check builds it with -spec linux-clang when
# libFuzzer is available). The reader's source is compiled in directly rather
# than linked from the engine library, so it carries the fuzzer's coverage
# instrumentation and the fuzzer can steer towards its unexplored branches.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = app
TARGET = fuzz_bytereader
QT = core

INCLUDEPATH += $$TAVERN_ROOT/src/engine
HEADERS += $$TAVERN_ROOT/src/engine/bytereader.h
SOURCES += fuzz_bytereader.cpp $$TAVERN_ROOT/src/engine/bytereader.cpp

FUZZ_FLAGS = -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
QMAKE_LFLAGS += $$FUZZ_FLAGS
