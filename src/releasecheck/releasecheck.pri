# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the release check (the window's
# area, the tavern program and their tests). Like net.pri it assumes the
# program sits two levels below the build root (src/cli, tests/<name>). The
# library calls the download layer and the engine, so both follow it on the
# link line.
INCLUDEPATH += $$TAVERN_ROOT/src/releasecheck
DEPENDPATH += $$TAVERN_ROOT/src/releasecheck

TAVERN_RELEASECHECK_DIR = $$clean_path($$OUT_PWD/../../src/releasecheck)
LIBS += -L$$TAVERN_RELEASECHECK_DIR -ltavernreleasecheck
PRE_TARGETDEPS += $$TAVERN_RELEASECHECK_DIR/libtavernreleasecheck.a

include($$TAVERN_ROOT/src/net/net.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)
