# SPDX-License-Identifier: GPL-3.0-or-later
# Tavern updating itself (updater.h): the newest release's files, their
# addresses and checksums, the download, and the hand-over to the new
# Tavern's own self-install; and the `self-update` command. A static
# library of its own: it calls the release check (src/releasecheck), the
# download layer (src/net), the self-install (src/selfinstall) and the
# game directory's lock (src/launch); the window and the command line link
# it through selfupdate.pri.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernselfupdate
QT = core network

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/releasecheck $$TAVERN_ROOT/src/selfinstall \
    $$TAVERN_ROOT/src/launch $$TAVERN_ROOT/src/locations $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/install $$TAVERN_ROOT/src/fetch \
    $$TAVERN_ROOT/src/unity

HEADERS += \
    $$PWD/releaseassets.h \
    $$PWD/selfupdatecommands.h \
    $$PWD/updater.h

SOURCES += \
    $$PWD/releaseassets.cpp \
    $$PWD/selfupdatecommands.cpp \
    $$PWD/updater.cpp
