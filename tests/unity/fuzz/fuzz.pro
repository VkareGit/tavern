# SPDX-License-Identifier: GPL-3.0-or-later
# libFuzzer harnesses of the Unity player installer's readers, built by
# tests/unity/run with -spec linux-clang: the xar TOC parser and the cpio
# reader (with the gzip decoder in front when the input is gzip). Both link
# lib/, an instrumented copy of the offline sources (src/unity/parsers.pri)
# and the two engine files they use.
TEMPLATE = subdirs

SUBDIRS = lib xartoc cpio
xartoc.depends = lib
cpio.depends = lib
