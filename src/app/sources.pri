# SPDX-License-Identifier: GPL-3.0-or-later
# The window area's sources, shared by app.pro (the library) and nothing else;
# programs link the library through app.pri.
HEADERS += \
    $$PWD/backend.h \
    $$PWD/fakebackend.h \
    $$PWD/folderstate.h \
    $$PWD/loginlibrary.h \
    $$PWD/loginprovider.h \
    $$PWD/realbackend.h \
    $$PWD/settings.h \
    $$PWD/settingsfile.h \
    $$PWD/tavernupdate.h \
    $$PWD/theme.h \
    $$PWD/thistavern.h \
    $$PWD/translator.h \
    $$PWD/weblogin.h \
    $$PWD/window.h

SOURCES += \
    $$PWD/backend.cpp \
    $$PWD/fakebackend.cpp \
    $$PWD/folderstate.cpp \
    $$PWD/loginlibrary.cpp \
    $$PWD/loginprovider.cpp \
    $$PWD/realbackend.cpp \
    $$PWD/settings.cpp \
    $$PWD/settingsfile.cpp \
    $$PWD/tavernupdate.cpp \
    $$PWD/theme.cpp \
    $$PWD/thistavern.cpp \
    $$PWD/translator.cpp \
    $$PWD/weblogin.cpp \
    $$PWD/window.cpp

RESOURCES += $$PWD/app.qrc $$PWD/illustrations.qrc
