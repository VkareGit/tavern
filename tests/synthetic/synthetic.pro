# SPDX-License-Identifier: GPL-3.0-or-later
# The synthetic builds of a fake game (syntheticbuild.h, syntheticgame.h)
# and their recordings on disk (recording.h): a static library the tests,
# tests/synthetictool and the fuzz seeds share. synthetic.pri links it.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavern-synthetic
# network: serveBuild routes a build on the local test server (tests/net).
QT = core network

INCLUDEPATH += $$TAVERN_ROOT/tests/net
DEFINES += TAVERN_BUILD_ROOT=\\\"$$clean_path($$OUT_PWD/../..)\\\"

HEADERS += blteencoder.h deflate.h recording.h syntheticbuild.h syntheticgame.h
SOURCES += assembly.cpp blteencoder.cpp deflate.cpp recording.cpp servebuild.cpp syntheticbuild.cpp syntheticgame.cpp
