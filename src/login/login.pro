# SPDX-License-Identifier: GPL-3.0-or-later
# The window's part of the login area (task 35): LoginController and
# LoginView.qml on Qt WebEngine. Links next to tavernlogincallback (see
# login.pri).
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernlogin
QT = core gui network qml quick webenginecore webenginequick

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

INCLUDEPATH += $$TAVERN_ROOT/src/game
include(sources.pri)
HEADERS += $$LOGIN_VIEW_HEADERS
SOURCES += $$LOGIN_VIEW_SOURCES
RESOURCES += login.qrc
