#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs, in a check system, the libraries the AppImage expects of every
# desktop and therefore does not carry: the C and C++ libraries, the GL,
# EGL and GBM loaders, the X11, xcb and Wayland client libraries,
# fontconfig, freetype, harfbuzz, ALSA's library, zlib and a few more
# (linuxdeploy's exclude list,
# https://github.com/AppImageCommunity/pkg2appimage/blob/master/excludelist).
# The list itself is measured by the build: every NEEDED entry of every file
# in the AppImage that no file inside provides (host-libraries.txt next to
# the AppImage). Plus one font and the CA certificates, which a desktop always
# has (Tavern talks to Blizzard over HTTPS). Nothing of
# Qt, no compiler. Runs as root of the check system
# (packaging/appimage/check); the list is /opt/host-libraries.txt.
set -eu

LIST=/opt/host-libraries.txt
. /etc/os-release

if command -v dnf >/dev/null 2>&1; then
    # Fedora's packages provide their sonames as "libX.so.N()(64bit)".
    set --
    while read -r soname; do
        set -- "$@" "$soname()(64bit)"
    done <"$LIST"
    dnf -y -q --setopt=install_weak_deps=False install "$@" dejavu-sans-fonts ca-certificates
    dnf clean all >/dev/null
elif command -v apt-get >/dev/null 2>&1; then
    # Debian and Ubuntu name packages differently; the soname table below
    # is from packages.debian.org and packages.ubuntu.com. A soname not in
    # it stops the check, so a change of the list is noticed.
    package_of() {
        case "$1" in
            ld-linux-x86-64.so.2|libc.so.6|libm.so.6|libresolv.so.2) echo libc6 ;;
            libstdc++.so.6) echo libstdc++6 ;;
            libgcc_s.so.1) echo libgcc-s1 ;;
            libz.so.1) echo zlib1g ;;
            libasound.so.2) echo libasound2t64 ;;
            libcom_err.so.2) echo libcom-err2 ;;
            libEGL.so.1) echo libegl1 ;;
            libGLX.so.0) echo libglx0 ;;
            libOpenGL.so.0) echo libopengl0 ;;
            libGL.so.1) echo libgl1 ;;
            libgbm.so.1) echo libgbm1 ;;
            libdrm.so.2) echo libdrm2 ;;
            libexpat.so.1) echo libexpat1 ;;
            libfontconfig.so.1) echo libfontconfig1 ;;
            libfreetype.so.6) echo libfreetype6 ;;
            libharfbuzz.so.0) echo libharfbuzz0b ;;
            libgmp.so.10) echo libgmp10 ;;
            libICE.so.6) echo libice6 ;;
            libSM.so.6) echo libsm6 ;;
            libX11.so.6) echo libx11-6 ;;
            libX11-xcb.so.1) echo libx11-xcb1 ;;
            libxcb.so.1) echo libxcb1 ;;
            libxcb-dri3.so.0) echo libxcb-dri3-0 ;;
            libwayland-client.so.0) echo libwayland-client0 ;;
            libwayland-egl.so.1) echo libwayland-egl1 ;;
            libwayland-cursor.so.0) echo libwayland-cursor0 ;;
            *) echo "host-libraries.sh: no Debian/Ubuntu package known for $1" >&2; return 1 ;;
        esac
    }
    packages="fonts-dejavu-core ca-certificates"
    while read -r soname; do
        packages="$packages $(package_of "$soname")"
    done <"$LIST"
    export DEBIAN_FRONTEND=noninteractive
    apt-get -q update >/dev/null
    # shellcheck disable=SC2086 # one word per package
    apt-get -q install -y --no-install-recommends $packages >/dev/null
    apt-get clean
else
    echo "host-libraries.sh: no dnf and no apt-get in $PRETTY_NAME" >&2
    exit 1
fi
echo "installed the libraries every desktop has ($(wc -l <"$LIST") sonames), one font and the CA certificates"
