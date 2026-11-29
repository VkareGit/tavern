# SPDX-License-Identifier: GPL-3.0-or-later
# The login area's sources in two lists: the part the command line needs
# (no Qt WebEngine: the callback channel, the address policy, the callback
# shape record) and the window's part (the controller and the QML view).
LOGIN_CALLBACK_HEADERS = \
    $$PWD/callbackchannel.h \
    $$PWD/callbackshape.h \
    $$PWD/loginpolicy.h

LOGIN_CALLBACK_SOURCES = \
    $$PWD/callbackchannel.cpp \
    $$PWD/callbackshape.cpp \
    $$PWD/loginpolicy.cpp

LOGIN_VIEW_HEADERS = \
    $$PWD/loginbridge.h \
    $$PWD/logincontroller.h \
    $$PWD/loginmodule.h \
    $$PWD/pagestyle.h

LOGIN_VIEW_SOURCES = \
    $$PWD/logincontroller.cpp \
    $$PWD/loginmodule.cpp \
    $$PWD/pagestyle.cpp
