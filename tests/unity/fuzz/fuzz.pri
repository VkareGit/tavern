# SPDX-License-Identifier: GPL-3.0-or-later
# Shared by both harnesses.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = app
QT = core

INCLUDEPATH += $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/engine

FUZZ_UNITY_DIR = $$clean_path($$OUT_PWD/../lib)
LIBS += -L$$FUZZ_UNITY_DIR -ltavern-fuzz-unity
PRE_TARGETDEPS += $$FUZZ_UNITY_DIR/libtavern-fuzz-unity.a
CONFIG += link_pkgconfig
PKGCONFIG += zlib

FUZZ_FLAGS = -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
QMAKE_LFLAGS += $$FUZZ_FLAGS
