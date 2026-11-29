# The libFuzzer harnesses, one directory each. Not part of tavern.pro because
# they need clang: bin/check builds this project with -spec linux-clang when
# libFuzzer is available and runs every harness, splitting FUZZ_SECONDS
# between them.
TEMPLATE = subdirs

SUBDIRS = blte bytereader textparsers
