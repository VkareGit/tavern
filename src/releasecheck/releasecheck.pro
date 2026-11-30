# SPDX-License-Identifier: GPL-3.0-or-later
# Whether a newer Tavern is out: the answer of the project's latest
# release, the once-a-day record kept in Tavern's state directory, and the
# check itself over the download layer. A static library of its own; the
# window and the `version --check` command link it through
# releasecheck.pri.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernreleasecheck
QT = core network

QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

include(sources.pri)
HEADERS += releasewatch.h
SOURCES += releasewatch.cpp
