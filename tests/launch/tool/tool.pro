# SPDX-License-Identifier: GPL-3.0-or-later
# tavern-launch-tool (see main.cpp): the launch area's commands and the
# evidence steps, until src/cli registers launch and selftest. Built at
# <build root>/tests/launchtool so launch.pri's relative paths hold.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/launch/launch.pri)

TEMPLATE = app
TARGET = tavern-launch-tool
QT = core network
CONFIG += console

SOURCES += main.cpp
