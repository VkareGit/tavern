# SPDX-License-Identifier: GPL-3.0-or-later
# One Qt Test binary per area, named tst_<area>; bin/test runs every one.
TEMPLATE = subdirs

SUBDIRS = app archiveindex blte bltestream bytereader cli encodingtable fetch fetchbench game install installmanifest killtest launch locations login net plan realbackend store unity versionservice
