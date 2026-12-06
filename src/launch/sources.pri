# SPDX-License-Identifier: GPL-3.0-or-later
# The launch area's sources, in one list; a new module is added here once.
HEADERS += \
    $$PWD/elfexports.h \
    $$PWD/gameend.h \
    $$PWD/gameprocess.h \
    $$PWD/installlock.h \
    $$PWD/launchcommands.h \
    $$PWD/launchresult.h \
    $$PWD/launchspec.h \
    $$PWD/managedimports.h \
    $$PWD/preflight.h \
    $$PWD/processref.h \
    $$PWD/selftest.h \
    $$PWD/standins.h

SOURCES += \
    $$PWD/elfexports.cpp \
    $$PWD/gameend.cpp \
    $$PWD/gameprocess.cpp \
    $$PWD/installlock.cpp \
    $$PWD/launchcommands.cpp \
    $$PWD/launchresult.cpp \
    $$PWD/launchspec.cpp \
    $$PWD/managedimports.cpp \
    $$PWD/preflight.cpp \
    $$PWD/processref.cpp \
    $$PWD/selftest.cpp \
    $$PWD/standins.cpp
