# SPDX-License-Identifier: GPL-3.0-or-later
# Included by every program that links the download layer (the tests now, the
# installer and the command line later). Like engine.pri it assumes the
# program sits two levels below the build root (src/cli, tests/<name>), so
# separate build directories stay apart.
INCLUDEPATH += $$TAVERN_ROOT/src/net $$TAVERN_ROOT/src/engine
DEPENDPATH += $$TAVERN_ROOT/src/net

TAVERN_NET_DIR = $$clean_path($$OUT_PWD/../../src/net)
LIBS += -L$$TAVERN_NET_DIR -ltavernnet
PRE_TARGETDEPS += $$TAVERN_NET_DIR/libtavernnet.a

QT *= network
