# SPDX-License-Identifier: GPL-3.0-or-later
# The game area's sources, in one list; a new module is added here once.
HEADERS += \
    $$PWD/atomicfile.h \
    $$PWD/clientconfig.h \
    $$PWD/gamehome.h \
    $$PWD/gameoptions.h \
    $$PWD/gameprofile.h \
    $$PWD/gameresult.h \
    $$PWD/keyvaluelines.h \
    $$PWD/logincallback.h \
    $$PWD/secret.h \
    $$PWD/tokencipher.h \
    $$PWD/tokenfile.h \
    $$PWD/tokenplace.h

SOURCES += \
    $$PWD/atomicfile.cpp \
    $$PWD/clientconfig.cpp \
    $$PWD/gamehome.cpp \
    $$PWD/gameoptions.cpp \
    $$PWD/gameprofile.cpp \
    $$PWD/keyvaluelines.cpp \
    $$PWD/logincallback.cpp \
    $$PWD/secret.cpp \
    $$PWD/tokencipher.cpp \
    $$PWD/tokenfile.cpp \
    $$PWD/tokenplace.cpp

# AES-128-CBC and PBKDF2-HMAC-SHA1 for the token, and OPENSSL_cleanse for
# wiping it, from the system's OpenSSL.
CONFIG += link_pkgconfig
PKGCONFIG += libcrypto
