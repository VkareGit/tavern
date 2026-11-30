# SPDX-License-Identifier: GPL-3.0-or-later
# tavern-kill-test (task 27, tests/install/kill-test): kills `tavern install`
# at random moments against synthetic builds served by the local test
# server. Not a tst_* binary, so bin/test does not run it on its own; bin/check
# runs a short round of it. It links what the installer's tests link, for the
# synthetic builds (engine), the test server (Qt Network) and the fake Unity
# package (tests/unity), and starts the tavern binary next to it.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/install/install.pri)

TEMPLATE = app
TARGET = tavern-kill-test
QT = core network
CONFIG += console

INCLUDEPATH += $$TAVERN_ROOT/tests/install $$TAVERN_ROOT/tests/net $$TAVERN_ROOT/tests/unity
DEFINES += TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\" TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\"

HEADERS += $$TAVERN_ROOT/tests/install/syntheticbuild.h $$TAVERN_ROOT/tests/net/testserver.h $$TAVERN_ROOT/tests/unity/testpackages.h
SOURCES += main.cpp $$TAVERN_ROOT/tests/install/syntheticbuild.cpp $$TAVERN_ROOT/tests/net/testserver.cpp \
    $$TAVERN_ROOT/tests/unity/testpackages.cpp
