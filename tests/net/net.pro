include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/net/net.pri)

TEMPLATE = app
TARGET = tst_net
QT = core network testlib
CONFIG += testcase

HEADERS += testserver.h
SOURCES += testserver.cpp tst_net.cpp
