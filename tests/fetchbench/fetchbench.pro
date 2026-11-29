# SPDX-License-Identifier: GPL-3.0-or-later
# Measurements for task 24, not a test (bin/test runs only tst_*): the
# fetcher's throughput and memory against a local server in a child
# process, and the one real-network smoke check. See fetchbench.cpp.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/fetch/fetch.pri)
include($$TAVERN_ROOT/tests/fixtures.pri)

TEMPLATE = app
TARGET = fetchbench
QT = core network

INCLUDEPATH += $$TAVERN_ROOT/tests/net
HEADERS += $$TAVERN_ROOT/tests/net/testserver.h
SOURCES += $$TAVERN_ROOT/tests/net/testserver.cpp fetchbench.cpp
