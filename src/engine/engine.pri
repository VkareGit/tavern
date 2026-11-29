# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the engine: the command line, the tests
# and later the window. Every such program sits two levels below the build
# root (src/cli, tests/<name>), so the library is found relative to OUT_PWD;
# that keeps separate build directories (bin/check uses several) apart.
INCLUDEPATH += $$TAVERN_ROOT/src/engine
DEPENDPATH += $$TAVERN_ROOT/src/engine

TAVERN_ENGINE_DIR = $$clean_path($$OUT_PWD/../../src/engine)
LIBS += -L$$TAVERN_ENGINE_DIR -ltavern-engine
PRE_TARGETDEPS += $$TAVERN_ENGINE_DIR/libtavern-engine.a

# The engine is a static library, so its own dependencies are linked into
# every program that uses it.
CONFIG += link_pkgconfig
PKGCONFIG += zlib
