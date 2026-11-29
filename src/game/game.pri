# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the game area (its tests now, the
# command line and the window later). Like engine.pri it assumes the program
# sits two levels below the build root (src/cli, tests/<name>), so separate
# build directories stay apart.
INCLUDEPATH += $$TAVERN_ROOT/src/game
DEPENDPATH += $$TAVERN_ROOT/src/game

TAVERN_GAME_DIR = $$clean_path($$OUT_PWD/../../src/game)
LIBS += -L$$TAVERN_GAME_DIR -ltaverngame
PRE_TARGETDEPS += $$TAVERN_GAME_DIR/libtaverngame.a

# The library is static, so its own dependency is linked into the program.
CONFIG += link_pkgconfig
PKGCONFIG += libcrypto
