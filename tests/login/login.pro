# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
# login.pri before game.pri: the login libraries call into the game library,
# and a static library must come before the ones it uses on the link line.
include($$TAVERN_ROOT/src/login/login.pri)
include($$TAVERN_ROOT/src/game/game.pri)

TEMPLATE = app
TARGET = tst_login
QT += testlib quickcontrols2
CONFIG += testcase

# The QML sources (to check every string has a translation) are read from
# the source tree from any working directory.
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"

HEADERS += fakesite.h
SOURCES += fakesite.cpp tst_login.cpp webenginelsan.cpp
