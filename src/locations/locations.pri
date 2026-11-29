# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the Tavern folder area (the tavern
# program, through app.pri, and the tests). Like the other .pri files it
# assumes the program sits two levels below the build root. The installer
# and everything below it follow it on the link line (install.pri).
INCLUDEPATH += $$TAVERN_ROOT/src/locations
DEPENDPATH += $$TAVERN_ROOT/src/locations

TAVERN_LOCATIONS_DIR = $$clean_path($$OUT_PWD/../../src/locations)
LIBS += -L$$TAVERN_LOCATIONS_DIR -ltavernlocations
PRE_TARGETDEPS += $$TAVERN_LOCATIONS_DIR/libtavernlocations.a

include($$TAVERN_ROOT/src/install/install.pri)
