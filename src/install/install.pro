# The installer (tasks 25, 26 and 28): installs, updates and verifies a game
# directory as one transaction, and the two commands that run it, `tavern
# install` and `tavern verify`. A static library of its own, because it joins
# everything below it: the engine (plan, store), the fetcher and download
# layer, the Unity player installer and the game files (client.config).
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = taverninstall
QT = core network

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/fetch \
    $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/game
# Sizes and offsets here come from manifests and from the disk, like the
# engine's parser input, so narrowing conversions are errors here too.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

HEADERS += \
    $$PWD/filetree.h \
    $$PWD/installcommands.h \
    $$PWD/installer.h \
    $$PWD/installstate.h \
    $$PWD/playericon.h \
    $$PWD/standins.h

SOURCES += \
    $$PWD/filetree.cpp \
    $$PWD/installcommands.cpp \
    $$PWD/installer.cpp \
    $$PWD/installstate.cpp \
    $$PWD/playericon.cpp \
    $$PWD/standins.cpp
