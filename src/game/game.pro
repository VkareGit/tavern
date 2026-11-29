# SPDX-License-Identifier: GPL-3.0-or-later
# The game area: the login token, client.config and the game's own home
# directory (tasks 34 and 31; cards doc-7, doc-8, doc-4). A static library of
# its own next to the engine, so the command line, the window and the tests
# link it without the engine's parsers knowing about files in the game
# directory or about libcrypto.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = taverngame
QT = core

# Lengths here come from a browser address and from files the user may have
# edited, so the engine's narrowing warnings are errors here too.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

include(sources.pri)
