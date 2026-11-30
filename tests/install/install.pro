# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the installer (src/install): synthetic builds (tests/synthetic)
# served by the local HTTP server of the download tests and a fake Unity
# release API and package, both compiled in from tests/net and tests/unity,
# not copied. Some tests run the tavern command itself, built next to them.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/install/install.pri)
include($$TAVERN_ROOT/tests/synthetic/synthetic.pri)

TEMPLATE = app
TARGET = tst_install
QT = core network testlib
CONFIG += testcase

INCLUDEPATH += $$TAVERN_ROOT/tests/net $$TAVERN_ROOT/tests/unity
DEFINES += TAVERN_SOURCE_ROOT=\\\"$$TAVERN_ROOT\\\" TAVERN_BINARY=\\\"$$clean_path($$OUT_PWD/../../tavern)\\\" \
    TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\"

HEADERS += $$TAVERN_ROOT/tests/net/testserver.h $$TAVERN_ROOT/tests/unity/testpackages.h
SOURCES += tst_install.cpp $$TAVERN_ROOT/tests/net/testserver.cpp $$TAVERN_ROOT/tests/unity/testpackages.cpp
