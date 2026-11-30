# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the synthetic builds (tests/synthetic): the zlib writer, the BLTE
# encoder, the same bytes for the same seed, and the recordings checked by
# the two Python tools that read real ones (tools/verify_fixture_formats.py
# and bin/record-fixtures, run against the build served by the local test
# server of tests/net).
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)
include($$TAVERN_ROOT/tests/synthetic/synthetic.pri)

TEMPLATE = app
TARGET = tst_generator
QT = core network testlib
CONFIG += testcase

DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"
HEADERS += $$TAVERN_ROOT/tests/net/testserver.h
SOURCES += tst_generator.cpp $$TAVERN_ROOT/tests/net/testserver.cpp
