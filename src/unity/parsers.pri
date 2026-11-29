# SPDX-License-Identifier: GPL-3.0-or-later
# The parts of the Unity player installer that need no network: the game
# file header, the release API answer, the xar, gzip and cpio readers and the
# extraction into a staging directory. Listed apart so the fuzz harnesses
# (tests/unity/fuzz) can build them with the fuzzer's instrumentation
# without the download layer.
INCLUDEPATH += $$PWD $$TAVERN_ROOT/src/engine

HEADERS += \
    $$PWD/cpio.h \
    $$PWD/gzipstream.h \
    $$PWD/monoconfig.h \
    $$PWD/playerextract.h \
    $$PWD/playerfiles.h \
    $$PWD/releaseapi.h \
    $$PWD/unityversion.h \
    $$PWD/xar.h

SOURCES += \
    $$PWD/cpio.cpp \
    $$PWD/gzipstream.cpp \
    $$PWD/monoconfig.cpp \
    $$PWD/playerextract.cpp \
    $$PWD/playerfiles.cpp \
    $$PWD/releaseapi.cpp \
    $$PWD/unityversion.cpp \
    $$PWD/xar.cpp

# gzip and the xar table of contents are zlib streams.
CONFIG += link_pkgconfig
PKGCONFIG += zlib
