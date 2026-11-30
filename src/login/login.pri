# SPDX-License-Identifier: GPL-3.0-or-later
# Included by a program that shows the login (the window, tests/login).
# Include game.pri as well, after this file: the login libraries call into
# the game library, so they come first on the link line. Like game.pri it
# assumes the program sits two levels below the build root (src/cli,
# tests/<name>); the libraries are built in <build root>/src/login and
# <build root>/src/login/callback.
INCLUDEPATH += $$TAVERN_ROOT/src/login
DEPENDPATH += $$TAVERN_ROOT/src/login

TAVERN_LOGIN_DIR = $$clean_path($$OUT_PWD/../../src/login)
LIBS += -L$$TAVERN_LOGIN_DIR -ltavernlogin -L$$TAVERN_LOGIN_DIR/callback -ltavernlogincallback
PRE_TARGETDEPS += $$TAVERN_LOGIN_DIR/libtavernlogin.a $$TAVERN_LOGIN_DIR/callback/libtavernlogincallback.a
QT += network dbus qml quick webenginecore webenginequick
