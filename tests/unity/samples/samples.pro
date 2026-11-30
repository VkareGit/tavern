# SPDX-License-Identifier: GPL-3.0-or-later
# tavern-unity-samples: writes the Unity package's pieces as
# tests/unity/testpackages.cpp generates them (see main.cpp). Not a test;
# bin/fuzz and tests/unity/run cut the Unity fuzz seeds from what it writes.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = app
TARGET = tavern-unity-samples
QT = core
CONFIG += console link_pkgconfig
PKGCONFIG += zlib

INCLUDEPATH += $$TAVERN_ROOT/tests/unity
HEADERS += $$TAVERN_ROOT/tests/unity/testpackages.h
SOURCES += main.cpp $$TAVERN_ROOT/tests/unity/testpackages.cpp
