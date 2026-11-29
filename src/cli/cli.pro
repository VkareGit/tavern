# The tavern command: parses nothing itself and hands the arguments to the
# engine's command line, with the installer's and the launch area's commands
# added, so every command can be tested without a process. install.pri
# brings the launch area and everything below it.
include($$TAVERN_ROOT/common.pri)
include($$TAVERN_ROOT/src/install/install.pri)

TEMPLATE = app
TARGET = tavern
QT = core network

# The binary lands at the top of the build directory (build/tavern), where
# the Omarchy convention and the scripts expect it.
DESTDIR = $$clean_path($$OUT_PWD/../..)

SOURCES += main.cpp
