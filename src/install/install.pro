# SPDX-License-Identifier: GPL-3.0-or-later
# The installer (tasks 25, 26 and 28): installs, updates and verifies a game
# directory as one transaction, and the two commands that run it, `tavern
# install` and `tavern verify`. A static library of its own, because it joins
# everything below it: the engine (plan, store), the fetcher and download
# layer, the Unity player installer, the game files (client.config) and the
# launch area (the stand-in installer and the game directory's lock, which
# `tavern launch` and `tavern selftest` share). Nothing below calls it.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = taverninstall
QT = core network

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/fetch \
    $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/launch
# Sizes and offsets here come from manifests and from the disk, like the
# engine's parser input, so narrowing conversions are errors here too.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

HEADERS += \
    $$PWD/filetree.h \
    $$PWD/gamestatus.h \
    $$PWD/installcommands.h \
    $$PWD/installer.h \
    $$PWD/installstate.h \
    $$PWD/playericon.h

SOURCES += \
    $$PWD/filetree.cpp \
    $$PWD/gamestatus.cpp \
    $$PWD/installcommands.cpp \
    $$PWD/installer.cpp \
    $$PWD/installstate.cpp \
    $$PWD/playericon.cpp
