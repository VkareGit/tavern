# The window area (tasks 38, 40, 42): the Backend seam, the fake backend that
# the tests and screenshots drive, the Omarchy theme and language, and the
# QML compiled in through app.qrc. A static library of its own, like the other
# areas, so the program and the tests link the same objects and resources.
include($$TAVERN_ROOT/common.pri)

TEMPLATE = lib
CONFIG += staticlib
TARGET = tavernapp
QT = core gui qml quick quickcontrols2

include(sources.pri)
