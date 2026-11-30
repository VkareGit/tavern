# SPDX-License-Identifier: GPL-3.0-or-later
# A Tavern that runs from an AppImage installs and removes itself in the
# person's home (selfinstall.h), with the `self-install`, `self-uninstall`
# and `self-status` commands. A static library of its own: it calls the
# login's AppImage entry (src/login/appimageentry.h), the Tavern folder
# (src/locations) and the game directory's lock (src/launch); the window
# and the command line link it through selfinstall.pri.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernselfinstall
QT = core dbus

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/login $$TAVERN_ROOT/src/locations $$TAVERN_ROOT/src/launch \
    $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/install $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/fetch $$TAVERN_ROOT/src/unity

HEADERS += \
    $$PWD/gameremoval.h \
    $$PWD/selfinstall.h \
    $$PWD/selfinstallcommands.h

SOURCES += \
    $$PWD/gameremoval.cpp \
    $$PWD/selfinstall.cpp \
    $$PWD/selfinstallcommands.cpp
