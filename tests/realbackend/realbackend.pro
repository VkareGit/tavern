# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the real backend (src/app/realbackend.h, task 63): the window's
# whole journey offline, against the synthetic builds of tests/install served
# by the local server of tests/net and the fake Unity package of tests/unity,
# compiled in from there, not copied.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/app/app.pri)

TEMPLATE = app
TARGET = tst_realbackend
QT += network testlib
CONFIG += testcase

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/fetch $$TAVERN_ROOT/src/unity \
    $$TAVERN_ROOT/src/game $$TAVERN_ROOT/src/launch $$TAVERN_ROOT/src/install \
    $$TAVERN_ROOT/tests/install $$TAVERN_ROOT/tests/net $$TAVERN_ROOT/tests/unity $$TAVERN_ROOT/tests/login
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\" TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\"

# The login's fake site (tests/login) for the journey through the login page.
HEADERS += $$TAVERN_ROOT/tests/install/syntheticbuild.h $$TAVERN_ROOT/tests/net/testserver.h $$TAVERN_ROOT/tests/unity/testpackages.h \
    $$TAVERN_ROOT/tests/login/fakesite.h
SOURCES += tst_realbackend.cpp $$TAVERN_ROOT/tests/install/syntheticbuild.cpp $$TAVERN_ROOT/tests/net/testserver.cpp \
    $$TAVERN_ROOT/tests/unity/testpackages.cpp $$TAVERN_ROOT/tests/login/fakesite.cpp $$TAVERN_ROOT/tests/login/webenginelsan.cpp
