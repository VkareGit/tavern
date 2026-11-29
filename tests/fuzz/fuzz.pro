# The libFuzzer harnesses, one directory each, and the instrumented engine
# library they all link. Not part of tavern.pro because they need clang:
# bin/check builds this project with -spec linux-clang when libFuzzer is
# available and runs every harness, splitting FUZZ_SECONDS between them.
TEMPLATE = subdirs

SUBDIRS = engine archiveindex blte bytereader encodingtable installmanifest textparsers
archiveindex.depends = engine
blte.depends = engine
bytereader.depends = engine
encodingtable.depends = engine
installmanifest.depends = engine
textparsers.depends = engine
