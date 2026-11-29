# SPDX-License-Identifier: GPL-3.0-or-later
# Starting the game (tasks 32 and 33; card doc-8): the launch check, the
# stand-in install and check, the launch description, the running game's
# handle and the headless self-test. A static library of its own; it reads
# the game area (src/game) and the Unity player installer (src/unity) and
# leaves both unchanged.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernlaunch
QT = core

# Offsets and counts here come from the game's DLLs and from ELF files, so
# narrowing conversions are errors here too.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

INCLUDEPATH += $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/engine

include(sources.pri)
