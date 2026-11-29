# SPDX-License-Identifier: GPL-3.0-or-later
# The Unity player installer's sources: the offline parts (parsers.pri) and
# ensurePlayer, which downloads through the download layer.
include(parsers.pri)

INCLUDEPATH += $$TAVERN_ROOT/src/net

HEADERS += $$PWD/ensureplayer.h
SOURCES += $$PWD/ensureplayer.cpp
