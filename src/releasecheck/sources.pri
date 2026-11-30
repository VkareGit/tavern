# SPDX-License-Identifier: GPL-3.0-or-later
# The release check's readers (versions, the project's address, the latest
# release's answer, the record), for releasecheck.pro and the fuzz harness
# (tests/fuzz/releasecheck), which compiles them with its own
# instrumentation; releasecheck.pro adds the check itself.
INCLUDEPATH += $$PWD $$TAVERN_ROOT/src/engine $$TAVERN_ROOT/src/net

HEADERS += $$PWD/tavernrelease.h $$PWD/checkrecord.h
SOURCES += $$PWD/tavernrelease.cpp $$PWD/checkrecord.cpp $$PWD/projectaddress.cpp
