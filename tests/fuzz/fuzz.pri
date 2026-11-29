# SPDX-License-Identifier: GPL-3.0-or-later
# Shared by every harness. The engine is linked from tests/fuzz/engine, a
# static library of the engine's sources built with the fuzzer's coverage
# instrumentation, so the fuzzer can steer towards their unexplored branches.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = app
QT = core

INCLUDEPATH += $$TAVERN_ROOT/src/engine

FUZZ_ENGINE_DIR = $$clean_path($$OUT_PWD/../engine)
LIBS += -L$$FUZZ_ENGINE_DIR -ltavern-fuzz-engine
PRE_TARGETDEPS += $$FUZZ_ENGINE_DIR/libtavern-fuzz-engine.a
CONFIG += link_pkgconfig
PKGCONFIG += zlib

FUZZ_FLAGS = -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
QMAKE_LFLAGS += $$FUZZ_FLAGS
