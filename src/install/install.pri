# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the installer (the tavern command and
# the installer's tests). Like the other .pri files it assumes the program
# sits two levels below the build root (src/cli, tests/<name>). The libraries
# it calls follow it on the link line: the launch area (with the game files,
# the Unity player, the download layer and the engine, launch.pri), then the
# fetcher (fetch.pri), which needs the download layer and the engine again.
INCLUDEPATH += $$TAVERN_ROOT/src/install
DEPENDPATH += $$TAVERN_ROOT/src/install

TAVERN_INSTALL_DIR = $$clean_path($$OUT_PWD/../../src/install)
LIBS += -L$$TAVERN_INSTALL_DIR -ltaverninstall
PRE_TARGETDEPS += $$TAVERN_INSTALL_DIR/libtaverninstall.a

include($$TAVERN_ROOT/src/launch/launch.pri)
include($$TAVERN_ROOT/src/fetch/fetch.pri)
