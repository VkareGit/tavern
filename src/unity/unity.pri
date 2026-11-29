# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the Unity player installer (its
# tests now, the command line later). Like engine.pri and net.pri it assumes
# the program sits two levels below the build root (src/cli, tests/<name>).
# The library calls the download layer and the engine, so both follow it on
# the link line, in that order.
INCLUDEPATH += $$TAVERN_ROOT/src/unity
DEPENDPATH += $$TAVERN_ROOT/src/unity

TAVERN_UNITY_DIR = $$clean_path($$OUT_PWD/../../src/unity)
LIBS += -L$$TAVERN_UNITY_DIR -ltavernunity
PRE_TARGETDEPS += $$TAVERN_UNITY_DIR/libtavernunity.a

include($$TAVERN_ROOT/src/net/net.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)
