# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)
include($$TAVERN_ROOT/tests/fixtures.pri)

TEMPLATE = app
TARGET = tst_installmanifest
QT = core testlib
CONFIG += testcase

SOURCES += tst_installmanifest.cpp
