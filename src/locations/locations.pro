# SPDX-License-Identifier: GPL-3.0-or-later
# The Tavern folder (task 70): where everything is (the resolver every
# command and the window ask), the checks a folder must pass, choosing it,
# keeping an earlier install, and moving the folder later; with the
# `tavern folder` command and the step that fills in the places other
# commands need. A static library of its own: it calls the installer's file
# steps (src/install filetree.h), the game directory's lock (src/launch) and
# the game area's atomic files (src/game), and nothing below calls it.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernlocations
QT = core

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/launch $$TAVERN_ROOT/src/install \
    $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/fetch $$TAVERN_ROOT/src/unity

HEADERS += \
    $$PWD/foldercheck.h \
    $$PWD/foldercommands.h \
    $$PWD/foldermove.h \
    $$PWD/places.h \
    $$PWD/resolver.h \
    $$PWD/savedlocations.h \
    $$PWD/space.h \
    $$PWD/treecopy.h

SOURCES += \
    $$PWD/foldercheck.cpp \
    $$PWD/foldercommands.cpp \
    $$PWD/foldermove.cpp \
    $$PWD/places.cpp \
    $$PWD/resolver.cpp \
    $$PWD/savedlocations.cpp \
    $$PWD/treecopy.cpp
