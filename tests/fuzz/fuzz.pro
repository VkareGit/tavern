# SPDX-License-Identifier: GPL-3.0-or-later
# The libFuzzer harnesses, one directory each, and the two instrumented
# libraries they link. Not part of tavern.pro because they need clang:
# bin/fuzz builds this project with -spec linux-clang when libFuzzer is
# available and runs every harness (bin/check calls it).
TEMPLATE = subdirs

# The engine's harnesses link engine/ only; the ones above the engine link
# parts/ as well (parts.pri).
ENGINE_HARNESSES = archiveindex blte bytereader encodingtable installmanifest releasecheck textparsers
PARTS_HARNESSES = callback contentrange elfexports gamefiles gamelogs gzip installstate launchsettings managedimports \
    monoconfig playericon releaseapi settings statefiles unityversion

SUBDIRS = engine parts $$ENGINE_HARNESSES $$PARTS_HARNESSES
parts.depends = engine
for(harness, ENGINE_HARNESSES): $${harness}.depends = engine
for(harness, PARTS_HARNESSES): $${harness}.depends = engine parts
