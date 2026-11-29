# SPDX-License-Identifier: GPL-3.0-or-later
# The download layer's sources, listed once for every build that compiles
# them (net.pro now; a fuzz harness for the header parsers could include it
# later the way tests/fuzz includes the engine's sources.pri).

# Only the Md5 type of the engine is used (a header-only alias), so the
# library needs the engine's headers but not its object code.
INCLUDEPATH += $$TAVERN_ROOT/src/engine

HEADERS += \
    $$PWD/contentrange.h \
    $$PWD/downloader.h \
    $$PWD/fetch.h \
    $$PWD/mirrorlist.h \
    $$PWD/netresult.h \
    $$PWD/request.h

SOURCES += \
    $$PWD/contentrange.cpp \
    $$PWD/downloader.cpp \
    $$PWD/fetch.cpp \
    $$PWD/mirrorlist.cpp \
    $$PWD/netresult.cpp
