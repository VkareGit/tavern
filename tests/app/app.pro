include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/app/app.pri)

TEMPLATE = app
TARGET = tst_app
QT += testlib
CONFIG += testcase

# The scripts and screenshot states are read from the source tree, and the
# icon from src/app, from any working directory.
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"

SOURCES += tst_app.cpp
