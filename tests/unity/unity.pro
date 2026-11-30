# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the Unity player installer (src/unity). The local HTTP server of
# the download tests (tests/net/testserver.*) stands in for Unity's API and
# CDN; it is compiled in from there, not copied. tests/fixtures.pri gives
# the recordings directory, where Unity's own excerpts are looked for.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/unity/unity.pri)
include($$TAVERN_ROOT/tests/fixtures.pri)

TEMPLATE = app
TARGET = tst_unity
QT = core network testlib
CONFIG += testcase

INCLUDEPATH += $$TAVERN_ROOT/tests/net
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"

HEADERS += testpackages.h $$TAVERN_ROOT/tests/net/testserver.h
SOURCES += testpackages.cpp tst_unity.cpp $$TAVERN_ROOT/tests/net/testserver.cpp
