# SPDX-License-Identifier: GPL-3.0-or-later
# The login area's sources in two lists: the part the command line needs
# (no Qt WebEngine: the callback channel, its D-Bus activation, the AppImage's
# login entry, the address policy, the callback shape record, the login
# status) and the window's
# part (the controller and the QML view).
LOGIN_CALLBACK_HEADERS = \
    $$PWD/appimageentry.h \
    $$PWD/callbackchannel.h \
    $$PWD/callbackshape.h \
    $$PWD/dbusactivation.h \
    $$PWD/loginpolicy.h \
    $$PWD/loginstatus.h

LOGIN_CALLBACK_SOURCES = \
    $$PWD/appimageentry.cpp \
    $$PWD/callbackchannel.cpp \
    $$PWD/callbackshape.cpp \
    $$PWD/dbusactivation.cpp \
    $$PWD/loginpolicy.cpp \
    $$PWD/loginstatus.cpp

LOGIN_VIEW_HEADERS = \
    $$PWD/loginbridge.h \
    $$PWD/logincontroller.h \
    $$PWD/loginmodule.h \
    $$PWD/pagestyle.h

LOGIN_VIEW_SOURCES = \
    $$PWD/logincontroller.cpp \
    $$PWD/loginmodule.cpp \
    $$PWD/pagestyle.cpp
