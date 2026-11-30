# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the release check (src/releasecheck). The local HTTP server of
# the download tests (tests/net/testserver.*) stands in for GitHub's API; it
# is compiled in from there, not copied. Nothing here reaches the network.
# `tavern version --check` is run as the built program (TAVERN_BINARY).
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/releasecheck/releasecheck.pri)

TEMPLATE = app
TARGET = tst_releasecheck
QT = core network testlib
CONFIG += testcase

INCLUDEPATH += $$TAVERN_ROOT/tests/net
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\"

HEADERS += $$TAVERN_ROOT/tests/net/testserver.h
SOURCES += tst_releasecheck.cpp $$TAVERN_ROOT/tests/net/testserver.cpp
