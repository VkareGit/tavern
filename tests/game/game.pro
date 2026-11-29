# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/game/game.pri)

TEMPLATE = app
TARGET = tst_game
QT = core testlib
CONFIG += testcase

# The vectors file and the reference client.config are found from any
# working directory through the compiled-in source root.
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"

SOURCES += tst_game.cpp
