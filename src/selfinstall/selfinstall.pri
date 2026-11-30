# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the self-install (the tavern
# program, through app.pri, and its tests). Like the other .pri files it
# assumes the program sits two levels below the build root. The libraries
# it calls follow it on the link line: the login's command-line part
# (appimageentry.h) and the Tavern folder with everything below it.
INCLUDEPATH += $$TAVERN_ROOT/src/selfinstall
DEPENDPATH += $$TAVERN_ROOT/src/selfinstall

TAVERN_SELFINSTALL_DIR = $$clean_path($$OUT_PWD/../../src/selfinstall)
LIBS += -L$$TAVERN_SELFINSTALL_DIR -ltavernselfinstall
PRE_TARGETDEPS += $$TAVERN_SELFINSTALL_DIR/libtavernselfinstall.a

include($$TAVERN_ROOT/src/login/logincallback.pri)
include($$TAVERN_ROOT/src/locations/locations.pri)
