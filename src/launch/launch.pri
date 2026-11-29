# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the launch area (its tests and tool
# now, the command line and the window later). Like engine.pri it assumes
# the program sits two levels below the build root (src/cli, tests/<name>).
# The library calls the game area, the Unity player installer, the download
# layer and the engine, so they follow it on the link line in that order.
INCLUDEPATH += $$TAVERN_ROOT/src/launch
DEPENDPATH += $$TAVERN_ROOT/src/launch

TAVERN_LAUNCH_DIR = $$clean_path($$OUT_PWD/../../src/launch)
LIBS += -L$$TAVERN_LAUNCH_DIR -ltavernlaunch
PRE_TARGETDEPS += $$TAVERN_LAUNCH_DIR/libtavernlaunch.a

include($$TAVERN_ROOT/src/game/game.pri)
include($$TAVERN_ROOT/src/unity/unity.pri)
