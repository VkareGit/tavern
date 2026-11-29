# SPDX-License-Identifier: GPL-3.0-or-later
# Fetching a build's objects: the network TactSource, the archive lookup and
# the parallel content fetcher that streams every object into the store. A
# static library of its own, because it joins the engine (parsers, store)
# and the download layer, which do not know about each other.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernfetch
QT = core network

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

HEADERS += \
    $$PWD/archivelocator.h \
    $$PWD/contentfetcher.h \
    $$PWD/networksource.h \
    $$PWD/objectsinks.h

SOURCES += \
    $$PWD/archivelocator.cpp \
    $$PWD/contentfetcher.cpp \
    $$PWD/networksource.cpp \
    $$PWD/objectsinks.cpp
