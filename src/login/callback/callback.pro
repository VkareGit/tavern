# SPDX-License-Identifier: GPL-3.0-or-later
# The command line's part of the login area (task 35): `tavern login
# --callback URI` hands the system browser's callback to the waiting window.
# No Qt WebEngine, no display. Qt D-Bus (part of qt6-base) for the
# browser's way back by D-Bus activation (dbusactivation.h). A static library of its own, built in its own
# directory (<build root>/src/login/callback) so it never shares a Makefile
# with the window's part; the sources stay in src/login.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernlogincallback
QT = core network dbus

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

INCLUDEPATH += $$TAVERN_ROOT/src/game
include(../sources.pri)
HEADERS += $$LOGIN_CALLBACK_HEADERS
SOURCES += $$LOGIN_CALLBACK_SOURCES
