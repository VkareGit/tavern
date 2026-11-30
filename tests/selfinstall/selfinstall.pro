# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of a Tavern AppImage installing and removing itself
# (src/selfinstall): stand-in images and throwaway home and XDG
# directories, kills at every named point (this program as its own helper),
# and the tavern program's commands (TAVERN_BINARY) with the variables an
# AppImage's runtime sets.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/selfinstall/selfinstall.pri)

TEMPLATE = app
TARGET = tst_selfinstall
QT = core dbus testlib
CONFIG += testcase

DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\" \
    TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\"

SOURCES += tst_selfinstall.cpp
