# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that uses the synthetic builds (tests/synthetic).
# Like the engine, the library is found relative to OUT_PWD: every such
# program sits two levels below the build root. A program that serves a
# build (serveBuild) compiles tests/net/testserver.cpp itself.
INCLUDEPATH += $$TAVERN_ROOT/tests/synthetic $$TAVERN_ROOT/tests/net
DEPENDPATH += $$TAVERN_ROOT/tests/synthetic

TAVERN_SYNTHETIC_DIR = $$clean_path($$OUT_PWD/../synthetic)
# The engine again after the library, which needs it.
LIBS = -L$$TAVERN_SYNTHETIC_DIR -ltavern-synthetic $$LIBS -L$$clean_path($$OUT_PWD/../../src/engine) -ltavern-engine
PRE_TARGETDEPS += $$TAVERN_SYNTHETIC_DIR/libtavern-synthetic.a
