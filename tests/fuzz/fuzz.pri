# Shared by every harness. The engine's sources are compiled into each
# harness directly rather than linked from the engine library, so they carry
# the fuzzer's coverage instrumentation and the fuzzer can steer towards
# their unexplored branches.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/sources.pri)

TEMPLATE = app
QT = core

INCLUDEPATH += $$TAVERN_ROOT/src/engine

FUZZ_FLAGS = -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
QMAKE_LFLAGS += $$FUZZ_FLAGS
