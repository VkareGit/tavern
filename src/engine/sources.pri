# SPDX-License-Identifier: GPL-3.0-or-later
# The engine's sources, in one list for the two builds that compile them: the
# engine library (engine.pro) and the instrumented copy every fuzz harness
# links (tests/fuzz/engine/engine.pro), which carries the fuzzer's coverage
# instrumentation. A new module is added here once.
HEADERS += \
    $$PWD/archiveindex.h \
    $$PWD/blockindex.h \
    $$PWD/blte.h \
    $$PWD/bltestream.h \
    $$PWD/bpsv.h \
    $$PWD/bytereader.h \
    $$PWD/programdir.h \
    $$PWD/canceltoken.h \
    $$PWD/cdnurl.h \
    $$PWD/commandline.h \
    $$PWD/dirhandle.h \
    $$PWD/encodingtable.h \
    $$PWD/fileindex.h \
    $$PWD/installlayout.h \
    $$PWD/installmanifest.h \
    $$PWD/installplan.h \
    $$PWD/md5.h \
    $$PWD/objectstore.h \
    $$PWD/result.h \
    $$PWD/tactconfig.h \
    $$PWD/tactsource.h \
    $$PWD/textfields.h \
    $$PWD/version.h \
    $$PWD/versionservice.h

SOURCES += \
    $$PWD/archiveindex.cpp \
    $$PWD/blockindex.cpp \
    $$PWD/blte.cpp \
    $$PWD/bltestream.cpp \
    $$PWD/bpsv.cpp \
    $$PWD/bytereader.cpp \
    $$PWD/canceltoken.cpp \
    $$PWD/cdnurl.cpp \
    $$PWD/commandline.cpp \
    $$PWD/encodingtable.cpp \
    $$PWD/fileindex.cpp \
    $$PWD/installlayout.cpp \
    $$PWD/installmanifest.cpp \
    $$PWD/installplan.cpp \
    $$PWD/md5.cpp \
    $$PWD/objectstore.cpp \
    $$PWD/tactconfig.cpp \
    $$PWD/tactsource.cpp \
    $$PWD/textfields.cpp \
    $$PWD/versionservice.cpp

# BLTE chunks in mode 'Z' are zlib streams. zlib is linked as a system
# library rather than through Qt's private copy, whose API Qt does not export.
CONFIG += link_pkgconfig
PKGCONFIG += zlib
