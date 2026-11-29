# SPDX-License-Identifier: GPL-3.0-or-later
# The download layer: HTTP requests with timeouts, retries, byte ranges,
# mirrors, size caps and cancellation. A static library of its own, next to the
# engine, so the installer (and the tests) link it without the engine's
# parsers having to know about the network.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernnet
QT = core network

# Lengths and offsets here come from servers, like the engine's parsers'
# input, so the same narrowing warnings are errors here too.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

include(sources.pri)
