# SPDX-License-Identifier: GPL-3.0-or-later
# The window area: the Backend seam, the real backend
# that calls the engine (install, launch, game files) and the fake one the
# tests and screenshots drive, the Omarchy theme and language, and the
# QML compiled in through app.qrc. A static library of its own, like the other
# areas, so the program and the tests link the same objects and resources.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
# resources_big: the illustrations are megabytes, which rcc then writes as an
# object file instead of a C++ array the compiler would have to chew through.
CONFIG += staticlib resources_big
TARGET = tavernapp
QT = core gui network qml quick quickcontrols2

# RealBackend calls the areas below it; their libraries are linked into the
# program through app.pri.
INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/fetch \
    $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/launch $$TAVERN_ROOT/src/install \
    $$TAVERN_ROOT/src/locations $$TAVERN_ROOT/src/releasecheck $$TAVERN_ROOT/src/selfinstall $$TAVERN_ROOT/src/selfupdate
# Only the login area's bridge header (loginbridge.h): the window reaches the
# login through the library it loads at start, never by linking Qt WebEngine.
INCLUDEPATH += $$TAVERN_ROOT/src/login

include(sources.pri)
