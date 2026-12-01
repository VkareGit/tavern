# SPDX-License-Identifier: GPL-3.0-or-later
# One Qt Test binary per area, named tst_<area>; bin/test runs every one.
# synthetic is the static library of synthetic builds the areas share, and
# synthetictool the command that writes them to disk (tavern-synthetic-build).
TEMPLATE = subdirs

AREAS = app archiveindex blte bltestream bytereader cli encodingtable fetch fetchbench game generator install installmanifest \
    killtest launch locations login net plan realbackend releasecheck selfinstall selfupdate store unity versionservice
SUBDIRS = synthetic synthetictool $$AREAS
synthetictool.depends = synthetic
for(area, AREAS): $${area}.depends = synthetic
