# The engine's sources, in one list for the two builds that compile them: the
# engine library (engine.pro) and the fuzz harnesses (tests/fuzz/fuzz.pri),
# which compile them directly so they carry the fuzzer's coverage
# instrumentation. A new module is added here once.
HEADERS += \
    $$PWD/blte.h \
    $$PWD/bpsv.h \
    $$PWD/bytereader.h \
    $$PWD/cdnurl.h \
    $$PWD/commandline.h \
    $$PWD/md5.h \
    $$PWD/result.h \
    $$PWD/tactconfig.h \
    $$PWD/textfields.h \
    $$PWD/version.h \
    $$PWD/versionservice.h

SOURCES += \
    $$PWD/blte.cpp \
    $$PWD/bpsv.cpp \
    $$PWD/bytereader.cpp \
    $$PWD/cdnurl.cpp \
    $$PWD/commandline.cpp \
    $$PWD/md5.cpp \
    $$PWD/tactconfig.cpp \
    $$PWD/textfields.cpp \
    $$PWD/versionservice.cpp

# BLTE chunks in mode 'Z' are zlib streams. zlib is linked as a system
# library rather than through Qt's private copy, whose API Qt does not export.
CONFIG += link_pkgconfig
PKGCONFIG += zlib
