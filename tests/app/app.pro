# SPDX-License-Identifier: GPL-3.0-or-later
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/app/app.pri)

TEMPLATE = app
TARGET = tst_app
QT += network testlib
CONFIG += testcase

# The scripts and screenshot states are read from the source tree, and the
# icon from src/app, from any working directory. The login library is the
# one the program loads (src/login/loginbridge.h), next to build/tavern.
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" \
    TAVERN_LOGIN_LIBRARY=\\\"$$clean_path($$OUT_PWD/../../libtavern-login.so)\\\"

# The login page's screenshots run on tests/login's fake login site.
INCLUDEPATH += $$TAVERN_ROOT/tests/login
HEADERS += $$TAVERN_ROOT/tests/login/fakesite.h callouts.h
SOURCES += tst_app.cpp callouts.cpp $$TAVERN_ROOT/tests/login/fakesite.cpp $$TAVERN_ROOT/tests/login/webenginelsan.cpp

# Under the sanitizers: the tests walk every item of the window, the login
# page's Qt WebEngine items included, and Qt WebEngine is built without RTTI,
# so UndefinedBehaviorSanitizer's vptr check cannot know their type and
# reports every call on them. Off for this test program only; the window
# area's own code (libtavernapp) keeps the check.
tavern_sanitize: QMAKE_CXXFLAGS += -fno-sanitize=vptr
