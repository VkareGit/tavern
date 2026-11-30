# SPDX-License-Identifier: GPL-3.0-or-later
# tavern-synthetic-build: writes the standard synthetic builds to disk as
# recordings (see main.cpp). Not a test; bin/fuzz and tools/referee run it.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)
include($$TAVERN_ROOT/tests/synthetic/synthetic.pri)

TEMPLATE = app
TARGET = tavern-synthetic-build
QT = core network
CONFIG += console

SOURCES += main.cpp
