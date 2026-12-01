# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the window area (the tavern program,
# whose `tavern open` is the window, and the window's tests). Like game.pri it assumes the program
# sits two levels below the build root (src/cli, tests/<name>), so separate
# build directories stay apart.
INCLUDEPATH += $$TAVERN_ROOT/src/app $$TAVERN_ROOT/src/login
DEPENDPATH += $$TAVERN_ROOT/src/app

TAVERN_APP_DIR = $$clean_path($$OUT_PWD/../../src/app)
LIBS += -L$$TAVERN_APP_DIR -ltavernapp
PRE_TARGETDEPS += $$TAVERN_APP_DIR/libtavernapp.a
QT += gui qml quick quickcontrols2

# Updating Tavern itself (before the release check and the self-install it calls).
include($$TAVERN_ROOT/src/selfupdate/selfupdate.pri)

# The window's notice of a newer Tavern.
include($$TAVERN_ROOT/src/releasecheck/releasecheck.pri)

# How this Tavern is installed, and installing it from its AppImage.
include($$TAVERN_ROOT/src/selfinstall/selfinstall.pri)

# The real backend asks the Tavern folder area where everything is; it, the installer and everything below follow on the link line.
include($$TAVERN_ROOT/src/locations/locations.pri)
