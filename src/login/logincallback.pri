# SPDX-License-Identifier: GPL-3.0-or-later
# Included by a program that only hands in the system browser's callback
# (the command line): no Qt WebEngine. Include game.pri as well, after this
# file. Like game.pri it assumes the program sits two levels below the build
# root (src/cli, tests/<name>).
INCLUDEPATH += $$TAVERN_ROOT/src/login
DEPENDPATH += $$TAVERN_ROOT/src/login

TAVERN_LOGIN_CALLBACK_DIR = $$clean_path($$OUT_PWD/../../src/login/callback)
LIBS += -L$$TAVERN_LOGIN_CALLBACK_DIR -ltavernlogincallback
PRE_TARGETDEPS += $$TAVERN_LOGIN_CALLBACK_DIR/libtavernlogincallback.a
QT += network dbus
