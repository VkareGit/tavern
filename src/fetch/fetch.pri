# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the fetch library. It needs the
# download layer and the engine after it on the link line, so it includes
# their .pri files itself; a program includes only this one.
INCLUDEPATH += $$TAVERN_ROOT/src/fetch
DEPENDPATH += $$TAVERN_ROOT/src/fetch

TAVERN_FETCH_DIR = $$clean_path($$OUT_PWD/../../src/fetch)
LIBS += -L$$TAVERN_FETCH_DIR -ltavernfetch
PRE_TARGETDEPS += $$TAVERN_FETCH_DIR/libtavernfetch.a

include($$TAVERN_ROOT/src/net/net.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)
