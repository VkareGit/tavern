# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links Tavern's own update (the tavern
# program, through app.pri, and its tests). Like the other .pri files it
# assumes the program sits two levels below the build root. The libraries
# it calls follow it on the link line: the release check with the download
# layer, and the self-install with everything below it.
INCLUDEPATH += $$TAVERN_ROOT/src/selfupdate
DEPENDPATH += $$TAVERN_ROOT/src/selfupdate

TAVERN_SELFUPDATE_DIR = $$clean_path($$OUT_PWD/../../src/selfupdate)
LIBS += -L$$TAVERN_SELFUPDATE_DIR -ltavernselfupdate
PRE_TARGETDEPS += $$TAVERN_SELFUPDATE_DIR/libtavernselfupdate.a

include($$TAVERN_ROOT/src/releasecheck/releasecheck.pri)
include($$TAVERN_ROOT/src/selfinstall/selfinstall.pri)
