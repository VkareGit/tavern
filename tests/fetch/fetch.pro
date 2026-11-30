# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/fetch/fetch.pri)
include($$TAVERN_ROOT/tests/fixtures.pri)

TEMPLATE = app
TARGET = tst_fetch
QT = core network testlib
CONFIG += testcase

# The scripted local HTTP server of the download layer's tests (compiled
# in, not copied); the synthetic builds come from tests/synthetic.
INCLUDEPATH += $$TAVERN_ROOT/tests/net
DEFINES += TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\"
HEADERS += $$TAVERN_ROOT/tests/net/testserver.h
SOURCES += $$TAVERN_ROOT/tests/net/testserver.cpp tst_fetch.cpp
