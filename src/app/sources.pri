# The window area's sources, shared by app.pro (the library) and nothing else;
# programs link the library through app.pri.
HEADERS += \
    $$PWD/backend.h \
    $$PWD/fakebackend.h \
    $$PWD/settings.h \
    $$PWD/theme.h \
    $$PWD/translator.h \
    $$PWD/window.h

SOURCES += \
    $$PWD/backend.cpp \
    $$PWD/fakebackend.cpp \
    $$PWD/settings.cpp \
    $$PWD/theme.cpp \
    $$PWD/translator.cpp \
    $$PWD/window.cpp

RESOURCES += $$PWD/app.qrc $$PWD/illustrations.qrc
