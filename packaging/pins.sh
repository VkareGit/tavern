# SPDX-License-Identifier: GPL-3.0-or-later
# Every file the packaging scripts download, with its pinned version and
# SHA-256. Sourced by packaging/lib/common.sh. A download whose sum differs
# is deleted and the script stops; nothing is installed outside build/.
#
# Where each sum comes from (checked when the pin was set, 2026-11-30):
#   - Ubuntu base: SHA256SUMS next to the tarball on cdimage.ubuntu.com
#   - Fedora container: Fedora-Container-45-1.4-x86_64-CHECKSUM next to it
#   - Debian: the official image library/debian:trixie-20261123 (built by
#     Debian's debuerreotype, https://github.com/debuerreotype/debuerreotype);
#     the registry addresses a layer by its SHA-256, so the digest is the sum
#   - linuxdeploy 1-alpha-20251107-1, appimagetool 1.9.1, type2-runtime
#     20251108: the sha256 digest GitHub lists for the release asset
#   - linuxdeploy-plugin-qt 1-alpha-20250213-1: GitHub lists no digest for
#     this asset; the sum is my own sha256sum of the first download

# The system the AppImage is built in (bin/package-appimage --base): its
# glibc is the oldest the image runs on, its Qt and Qt WebEngine are the
# ones the image carries. debian-13 (glibc 2.41, Qt 6.8.2) by default;
# ubuntu-26.04 (glibc 2.43, Qt 6.10.2) for a newer Chromium under the login
# page. packaging/README.md, "Which base", has the measured trade-off.
APPIMAGE_BASE=debian-13
# Ubuntu 26.04.1 LTS, a build base and a check system.
UBUNTU_2604_URL=https://cdimage.ubuntu.com/ubuntu-base/releases/26.04.1/release/ubuntu-base-26.04.1-base-amd64.tar.gz
UBUNTU_2604_SHA256=a496a960472ce474a59590b8987d3a1135d3cbef1991f3b1abe8cacfea8bf85a
# Where the build system's packages come from: the release with its updates
# and security fixes; the build writes every installed version next to the
# AppImage (build-packages.txt). To build from the archive frozen at a past
# moment, set it to https://snapshot.ubuntu.com/ubuntu/<YYYYMMDDTHHMMSSZ>
# (bin/package-appimage --archive URL); measured on 2026-11-30 it served
# 0.3 MB/s against 24 MB/s for the same file from archive.ubuntu.com, which
# makes the first build take hours. The snapshot answers over HTTPS only, so
# it works once the build system has its CA certificates, i.e. after one
# build from the plain archive (not after --clean).
UBUNTU_ARCHIVE=http://archive.ubuntu.com/ubuntu
# Debian's archive and its security archive, for a build system on Debian 13
# (bin/package-appimage --base debian-13, packaging/test-build debian-13).
# The release's packages come from the pinned base image's suite (trixie,
# with trixie-updates and trixie-security); the frozen form is
# https://snapshot.debian.org/archive/debian/<YYYYMMDDTHHMMSSZ> (and
# .../debian-security/...), which needs the CA certificates as above.
DEBIAN_ARCHIVE=http://deb.debian.org/debian
DEBIAN_SECURITY_ARCHIVE=http://deb.debian.org/debian-security

# Clean systems the package is checked on.
DEBIAN_IMAGE=library/debian
DEBIAN_TAG=trixie-20261123
DEBIAN_LAYER=sha256:133e21d3e00f3d2179ee10bc16a86f143abd8d09d42089b8b8542a3f01c80448
UBUNTU_2404_URL=https://cdimage.ubuntu.com/ubuntu-base/releases/24.04.5/release/ubuntu-base-24.04.5-base-amd64.tar.gz
UBUNTU_2404_SHA256=e77b6f10c2590cef872b33ee9f635a0e3fd1f57fb074c0e52b5c7f56147a0c86
FEDORA_45_URL=https://dl.fedoraproject.org/pub/fedora/linux/releases/45/Container/x86_64/images/Fedora-Container-Base-Generic-45-1.4.x86_64.oci.tar.xz
FEDORA_45_SHA256=cfd51bdc8a26bc6f23c6993145e19e9a2be4c7af2aefa1f309c5e05e5beac197

# AppImage tools, run inside the build system.
LINUXDEPLOY_URL=https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage
LINUXDEPLOY_SHA256=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
LINUXDEPLOY_QT_URL=https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-x86_64.AppImage
LINUXDEPLOY_QT_SHA256=15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724
APPIMAGETOOL_URL=https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage
APPIMAGETOOL_SHA256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
# The program at the head of every AppImage that mounts (or unpacks) the
# image; appimagetool would otherwise download whatever is newest.
APPIMAGE_RUNTIME_URL=https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64
APPIMAGE_RUNTIME_SHA256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
