# libFuzzer harness for the cpio reader and the gzip decoder; see fuzz_cpio.cpp.
include(../fuzz.pri)
TARGET = fuzz_cpio
SOURCES += fuzz_cpio.cpp
