# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the Tavern folder (src/locations, task 70): the resolver, every
# refusal of the folder check, keeping an earlier install, the move on one
# file system and across two (/dev/shm and /tmp), kills at each named point
# of the move, and the whole journey through the tavern command (choose,
# install, log in, update, log out) with nothing left outside the folder.
# The synthetic builds, the local server and the fake Unity package come
# from tests/install, tests/net and tests/unity, compiled in, not copied.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/locations/locations.pri)

TEMPLATE = app
TARGET = tst_locations
QT = core network testlib
CONFIG += testcase

INCLUDEPATH += $$TAVERN_ROOT/tests/install $$TAVERN_ROOT/tests/net $$TAVERN_ROOT/tests/unity
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\" \
    TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\"

HEADERS += $$TAVERN_ROOT/tests/install/syntheticbuild.h $$TAVERN_ROOT/tests/net/testserver.h $$TAVERN_ROOT/tests/unity/testpackages.h
SOURCES += tst_locations.cpp $$TAVERN_ROOT/tests/install/syntheticbuild.cpp $$TAVERN_ROOT/tests/net/testserver.cpp \
    $$TAVERN_ROOT/tests/unity/testpackages.cpp
