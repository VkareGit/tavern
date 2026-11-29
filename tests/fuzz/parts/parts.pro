# SPDX-License-Identifier: GPL-3.0-or-later
# Everything above the engine that reads bytes Tavern did not write itself,
# once more as a static library with the fuzzer's coverage instrumentation
# and the sanitizers: the game-file module (src/game), the Unity player's
# readers and marker (src/unity), the download layer (src/net), the launch
# check (src/launch), the install state and the player icon (src/install),
# the settings file (src/app) and the login callback's shape and address
# policy (src/login). The harnesses that need them link this library next to
# tests/fuzz/engine. A static library contributes only the objects a harness
# reaches, so a harness of the Content-Range parser does not carry the
# installer.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/game/sources.pri)
include($$TAVERN_ROOT/src/unity/sources.pri)
include($$TAVERN_ROOT/src/net/sources.pri)
include($$TAVERN_ROOT/src/launch/sources.pri)
include($$TAVERN_ROOT/src/login/sources.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavern-fuzz-parts
QT = core network

INCLUDEPATH += $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/unity $$TAVERN_ROOT/src/game \
    $$TAVERN_ROOT/src/launch $$TAVERN_ROOT/src/install $$TAVERN_ROOT/src/app $$TAVERN_ROOT/src/login

# Of src/install only the state file, its file helpers and the player icon;
# of src/app only the settings and their file; of src/login only the parts
# without the web engine.
HEADERS += $$TAVERN_ROOT/src/install/installstate.h $$TAVERN_ROOT/src/install/filetree.h \
    $$TAVERN_ROOT/src/install/playericon.h \
    $$TAVERN_ROOT/src/app/settings.h $$TAVERN_ROOT/src/app/settingsfile.h \
    $$LOGIN_CALLBACK_HEADERS
SOURCES += $$TAVERN_ROOT/src/install/installstate.cpp $$TAVERN_ROOT/src/install/filetree.cpp \
    $$TAVERN_ROOT/src/install/playericon.cpp \
    $$TAVERN_ROOT/src/app/settings.cpp $$TAVERN_ROOT/src/app/settingsfile.cpp \
    $$LOGIN_CALLBACK_SOURCES

FUZZ_FLAGS = -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
QMAKE_CXXFLAGS += $$FUZZ_FLAGS
