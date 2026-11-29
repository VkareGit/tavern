# SPDX-License-Identifier: GPL-3.0-or-later
# For tests that read the recorded server responses: the fixture directory is
# compiled in as an absolute path, so a test binary finds it from any working
# directory. tests/fixtures.h reads it (and lets TAVERN_FIXTURES override it).
INCLUDEPATH += $$PWD
HEADERS += $$PWD/fixtures.h
DEFINES += TAVERN_FIXTURES_DIR=\\\"$$TAVERN_ROOT/fixtures\\\"
