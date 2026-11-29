include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)

TEMPLATE = app
TARGET = tst_cli
QT = core testlib
CONFIG += testcase

SOURCES += tst_cli.cpp
