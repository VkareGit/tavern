# SPDX-License-Identifier: GPL-3.0-or-later
# The Unity player installer (task 29, card doc-5, decision 7): reads the
# Unity version the game needs, finds the linux-mono module of the macOS
# editor in Unity's release API, downloads it and extracts the six player
# files into the game directory. A static library of its own, next to the
# engine and the download layer, so its formats and its tests stay apart.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernunity
QT = core network

# Sizes, offsets and counts here come from downloaded files, like the
# engine's parser input, so narrowing conversions are errors here too.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

include(sources.pri)
