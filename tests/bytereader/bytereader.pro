# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)

TEMPLATE = app
TARGET = tst_bytereader
QT = core testlib
CONFIG += testcase

SOURCES += tst_bytereader.cpp
