# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the launch area (src/launch); see tst_launch.cpp.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/launch/launch.pri)

TEMPLATE = app
TARGET = tst_launch
QT = core network testlib
CONFIG += testcase

# The reference Unity config is found from any working directory.
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"

# The Unity version files of a fake game (tests/unity's builders).
INCLUDEPATH += $$TAVERN_ROOT/tests/unity
HEADERS += $$TAVERN_ROOT/tests/unity/testpackages.h
SOURCES += tst_launch.cpp $$TAVERN_ROOT/tests/unity/testpackages.cpp
