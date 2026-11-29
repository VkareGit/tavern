# SPDX-License-Identifier: GPL-3.0-or-later
# libtavern-login.so: the window's part of the login area (task 35) as a
# library the tavern program loads only when it opens the window, so the
# headless commands never load Qt WebEngine (see ../loginbridge.h). It is
# built from the area's two static libraries and the game library, and
# exports only the two entry points of exports.map.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += plugin no_plugin_name_prefix
TARGET = libtavern-login
QT = core gui network qml quick webenginecore webenginequick

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

# Next to the program: build/libtavern-login.so beside build/tavern.
DESTDIR = $$clean_path($$OUT_PWD/../../..)

INCLUDEPATH += $$TAVERN_ROOT/src/login $$TAVERN_ROOT/src/game
DEPENDPATH += $$TAVERN_ROOT/src/login $$TAVERN_ROOT/src/game

# This project sits three levels below the build root, so the libraries'
# directories are spelled out here instead of coming from login.pri and
# game.pri. The login libraries come first: they call the game library.
TAVERN_BUILD_ROOT = $$clean_path($$OUT_PWD/../../..)
LIBS += -L$$TAVERN_BUILD_ROOT/src/login -ltavernlogin \
    -L$$TAVERN_BUILD_ROOT/src/login/callback -ltavernlogincallback \
    -L$$TAVERN_BUILD_ROOT/src/game -ltaverngame
PRE_TARGETDEPS += $$TAVERN_BUILD_ROOT/src/login/libtavernlogin.a \
    $$TAVERN_BUILD_ROOT/src/login/callback/libtavernlogincallback.a \
    $$TAVERN_BUILD_ROOT/src/game/libtaverngame.a
CONFIG += link_pkgconfig
PKGCONFIG += libcrypto

# Only the two entry points are visible; every other symbol, those of the
# static libraries included, stays inside, so nothing here can take the
# place of the program's own copy of the game library.
QMAKE_LFLAGS += -Wl,--version-script=$$PWD/exports.map -Wl,--exclude-libs,ALL -Wl,-z,defs
OTHER_FILES += exports.map

SOURCES += plugin.cpp
