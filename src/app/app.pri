# Included by every program that links the window area (its tests now, the
# program behind `tavern open` later). Like game.pri it assumes the program
# sits two levels below the build root (src/cli, tests/<name>), so separate
# build directories stay apart.
INCLUDEPATH += $$TAVERN_ROOT/src/app
DEPENDPATH += $$TAVERN_ROOT/src/app

TAVERN_APP_DIR = $$clean_path($$OUT_PWD/../../src/app)
LIBS += -L$$TAVERN_APP_DIR -ltavernapp
PRE_TARGETDEPS += $$TAVERN_APP_DIR/libtavernapp.a
QT += gui qml quick quickcontrols2
