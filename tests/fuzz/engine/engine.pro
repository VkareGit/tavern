# SPDX-License-Identifier: GPL-3.0-or-later
# The engine's sources once more, as a static library built with the fuzzer's
# coverage instrumentation and the sanitizers, so the fuzzer can steer towards
# their unexplored branches. Every harness links this one library instead of
# compiling the engine again, which keeps the fuzz build as short with six
# harnesses as it was with three.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/sources.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavern-fuzz-engine
QT = core

INCLUDEPATH += $$TAVERN_ROOT/src/engine
# The same extra warnings as the engine library (src/engine/engine.pro).
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

# fuzzer-no-link: the coverage instrumentation without libFuzzer's main(),
# which only the harnesses link.
FUZZ_FLAGS = -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
