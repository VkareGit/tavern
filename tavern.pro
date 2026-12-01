# SPDX-License-Identifier: GPL-3.0-or-later
# The engine is a static library; the command line and the tests are thin
# programs that link it. The window (src/app) is a library too, linked into
# the same tavern program: `tavern` or `tavern open` opens it.
TEMPLATE = subdirs

SUBDIRS = engine net fetch unity game launch install locations logincallback login loginplugin releasecheck selfinstall selfupdate app cli tests

engine.subdir = src/engine
net.subdir = src/net
fetch.subdir = src/fetch
fetch.depends = engine net
unity.subdir = src/unity
unity.depends = engine net
game.subdir = src/game
# Starting the game: the launch check, the stand-in installer, the game
# directory's lock, the game process and the self-test.
launch.subdir = src/launch
launch.depends = engine net unity game
install.subdir = src/install
install.depends = engine net fetch unity game launch
# The Tavern folder: where everything is, choosing the folder and
# moving it; the window and every command ask it.
locations.subdir = src/locations
locations.depends = engine net fetch unity game launch install
# The Battle.net login: the command line's part without Qt
# WebEngine (the browser's callback), the window's part on Qt WebEngine, and
# that part as libtavern-login.so, which the window loads at start and the
# program never links (src/login/loginbridge.h).
logincallback.subdir = src/login/callback
logincallback.depends = game
login.subdir = src/login
login.depends = game logincallback
loginplugin.subdir = src/login/plugin
loginplugin.depends = game logincallback login
# Whether a newer Tavern is out (the window's notice, `version --check`).
releasecheck.subdir = src/releasecheck
releasecheck.depends = engine net
# A Tavern AppImage installing and removing itself (`self-install`).
selfinstall.subdir = src/selfinstall
selfinstall.depends = engine net fetch unity game launch install locations logincallback
# Tavern updating itself from its newest release (`self-update`).
selfupdate.subdir = src/selfupdate
selfupdate.depends = engine net fetch unity game launch install locations logincallback releasecheck selfinstall
app.subdir = src/app
app.depends = engine net fetch unity game launch install locations releasecheck selfinstall selfupdate
cli.subdir = src/cli
# loginplugin: not linked, but built with the program, which loads it.
cli.depends = engine install locations launch app logincallback loginplugin
tests.subdir = tests
tests.depends = engine net fetch unity game launch install locations logincallback login loginplugin releasecheck selfinstall selfupdate app cli
