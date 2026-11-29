# Included by every program that links the installer (the tavern command and
# the installer's tests). Like the other .pri files it assumes the program
# sits two levels below the build root (src/cli, tests/<name>). The libraries
# it calls follow it on the link line: Unity player, fetcher, game files,
# then the download layer and the engine (through fetch.pri and unity.pri).
INCLUDEPATH += $$TAVERN_ROOT/src/install
DEPENDPATH += $$TAVERN_ROOT/src/install

TAVERN_INSTALL_DIR = $$clean_path($$OUT_PWD/../../src/install)
LIBS += -L$$TAVERN_INSTALL_DIR -ltaverninstall
PRE_TARGETDEPS += $$TAVERN_INSTALL_DIR/libtaverninstall.a

INCLUDEPATH += $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/game
TAVERN_UNITY_DIR = $$clean_path($$OUT_PWD/../../src/unity)
LIBS += -L$$TAVERN_UNITY_DIR -ltavernunity
PRE_TARGETDEPS += $$TAVERN_UNITY_DIR/libtavernunity.a

include($$TAVERN_ROOT/src/game/game.pri)
include($$TAVERN_ROOT/src/fetch/fetch.pri)
