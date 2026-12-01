# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of Tavern updating itself (src/selfupdate). The local HTTP server of
# the download tests (tests/net/testserver.*) stands in for GitHub's API and
# release files; it is compiled in from there, not copied. Nothing here
# reaches the network. `tavern self-update` is run as the built program
# (TAVERN_BINARY), and this program plays the new Tavern's AppImage.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/selfupdate/selfupdate.pri)

TEMPLATE = app
TARGET = tst_selfupdate
QT = core network dbus testlib
CONFIG += testcase

INCLUDEPATH += $$TAVERN_ROOT/tests/net $$TAVERN_ROOT/src/launch
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\"

HEADERS += $$TAVERN_ROOT/tests/net/testserver.h
SOURCES += tst_selfupdate.cpp $$TAVERN_ROOT/tests/net/testserver.cpp
