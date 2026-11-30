# SPDX-License-Identifier: GPL-3.0-or-later
# For tests that read builds (tests/fixtures.h): the synthetic ones
# (tests/synthetic) and the recordings, whose default place,
# <root>/build/recordings, is compiled in as an absolute path so a test binary
# finds it from any working directory (TAVERN_RECORDINGS overrides it).
include($$PWD/synthetic/synthetic.pri)
INCLUDEPATH += $$PWD
HEADERS += $$PWD/fixtures.h
DEFINES += TAVERN_RECORDINGS_DIR=\\\"$$TAVERN_ROOT/build/recordings\\\"
