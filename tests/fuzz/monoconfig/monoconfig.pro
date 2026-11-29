# libFuzzer harness for the dllmap block in Mono's config; see fuzz_monoconfig.cpp.
include(../parts.pri)
TARGET = fuzz_monoconfig
SOURCES += fuzz_monoconfig.cpp
