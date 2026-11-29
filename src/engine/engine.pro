# The headless engine: everything Tavern does lives here, so the command line,
# the tests and the future window all run the same code.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavern-engine
QT = core

# The engine parses data that arrives over the network. A silent narrowing
# from a 64-bit length to a 32-bit one, or from signed to unsigned, is exactly
# the bug a parser must not have, so the engine also refuses those.
QMAKE_CXXFLAGS += -Wconversion -Wsign-conversion

HEADERS += \
    bytereader.h \
    commandline.h \
    version.h

SOURCES += \
    bytereader.cpp \
    commandline.cpp
