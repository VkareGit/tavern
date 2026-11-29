# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)

TEMPLATE = app
TARGET = tst_cli
QT = core testlib
CONFIG += testcase

# The tavern program itself, for the checks that need every command linked in.
DEFINES += TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\"

SOURCES += tst_cli.cpp
