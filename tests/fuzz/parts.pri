# SPDX-License-Identifier: GPL-3.0-or-later
# For the harnesses above the engine: fuzz.pri plus the instrumented
# tests/fuzz/parts library, which comes first on the link line because it
# calls the engine.
include(fuzz.pri)

QT += network
INCLUDEPATH += $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/launch \
    $$TAVERN_ROOT/src/install $$TAVERN_ROOT/src/app $$TAVERN_ROOT/src/login

FUZZ_PARTS_DIR = $$clean_path($$OUT_PWD/../parts)
LIBS = -L$$FUZZ_PARTS_DIR -ltavern-fuzz-parts $$LIBS
PRE_TARGETDEPS += $$FUZZ_PARTS_DIR/libtavern-fuzz-parts.a
PKGCONFIG += libcrypto
