# The tavern command: parses nothing itself and hands the arguments to the
# engine's command line, so every command can be tested without a process.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/engine/engine.pri)

TEMPLATE = app
TARGET = tavern
QT = core

# The binary lands at the top of the build directory (build/tavern), where
# the Omarchy convention and the scripts expect it.
DESTDIR = $$clean_path($$OUT_PWD/../..)

SOURCES += main.cpp
