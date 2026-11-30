# SPDX-License-Identifier: GPL-3.0-or-later
# The tavern command: parses nothing itself and hands the arguments to the
# engine's command line, with the installer's and the launch area's commands
# added, so every command can be tested without a process. install.pri
# brings the launch area and everything below it.
include($$TAVERN_ROOT/common.pri)
# `tavern login --callback` (src/login/callbackchannel.h), without Qt
# WebEngine; first, because it calls the game library app.pri brings.
include($$TAVERN_ROOT/src/login/logincallback.pri)
# app.pri brings the window area and, after it, the installer and
# everything below; the program decides at start whether it needs a display.
include($$TAVERN_ROOT/src/app/app.pri)

TEMPLATE = app
TARGET = tavern
QT = core network dbus gui qml quick quickcontrols2

# The binary lands at the top of the build directory (build/tavern), where
# the Omarchy convention and the scripts expect it.
DESTDIR = $$clean_path($$OUT_PWD/../..)

SOURCES += main.cpp
