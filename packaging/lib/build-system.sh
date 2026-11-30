#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs, in a build system (a Debian or Ubuntu base unpacked under
# build/packaging/systems, entered as its root by packaging/lib/common.sh
# system_root), every package Tavern's build needs, from the distribution's
# own archive. Runs inside that system; nothing outside it is written.
#
#   ARCHIVE=URL [SECURITY_ARCHIVE=URL] [WITH_TESTS=1] build-system.sh
#
# ARCHIVE is the archive of the release and its updates, SECURITY_ARCHIVE
# that of its security fixes (Debian keeps them apart; for Ubuntu both are
# the same archive). WITH_TESTS=1 adds what the unit tests start besides
# the program: dbus-daemon and gio for the login's D-Bus tests, the QML test
# module, git (tests/workdir), setfacl (tests/locations) and the fonts the
# window's tests measure with.
# A stamp in /var/lib remembers what was installed, so a second run does
# nothing.
#
# Sources: the archive layout and keyrings of each distribution
# (https://wiki.debian.org/SourcesList, deb822 sources in sources.list(5);
# https://help.ubuntu.com/community/Repositories/Ubuntu), the package names
# from packages.debian.org (trixie) and packages.ubuntu.com (resolute),
# looked up when this list was written.
set -eu

: "${ARCHIVE:?}"
SECURITY_ARCHIVE="${SECURITY_ARCHIVE:-$ARCHIVE}"
WITH_TESTS="${WITH_TESTS:-0}"
export DEBIAN_FRONTEND=noninteractive
. /etc/os-release

PACKAGES="
    g++ make pkgconf python3 file desktop-file-utils ca-certificates
    qmake6 qt6-base-dev qt6-base-dev-tools qt6-declarative-dev qt6-declarative-dev-tools
    qt6-webengine-dev qt6-webengine-dev-tools libssl-dev zlib1g-dev libgl-dev libopengl-dev
    qt6-qpa-plugins qt6-wayland qt6-svg-plugins qt6-image-formats-plugins
    qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-templates
    qml6-module-qtquick-layouts qml6-module-qtquick-shapes qml6-module-qtquick-dialogs
    qml6-module-qtquick-window qml6-module-qtqml-workerscript qml6-module-qtwebengine
    qml6-module-qtwebchannel qml6-module-qtqml qml6-module-qtqml-models
"
# The tests' fonts: fontconfig's "sans-serif" and "monospace" on a desktop
# of these distributions (DejaVu on Debian and Ubuntu, which their
# fontconfig-config names first), and Liberation, which the Arch machine
# the screenshots were taken on resolves "sans-serif" to.
TEST_PACKAGES="
    dbus-daemon libglib2.0-bin git qml6-module-qttest fonts-dejavu-core fonts-liberation fontconfig acl
"
# One stamp per list, so building the package after the tests (or the other
# way round) installs nothing again.
stamp_of() { printf '%s %s %s\n' "$ARCHIVE" "$SECURITY_ARCHIVE" "$1" | sha256sum | cut -d' ' -f1; }
wanted=""
if [ "$(cat /var/lib/tavern-packages 2>/dev/null || true)" != "$(stamp_of "$PACKAGES")" ]; then
    wanted="$PACKAGES"
fi
if [ "$WITH_TESTS" = 1 ] && [ "$(cat /var/lib/tavern-test-packages 2>/dev/null || true)" != "$(stamp_of "$TEST_PACKAGES")" ]; then
    wanted="$wanted $TEST_PACKAGES"
fi
if [ -z "$wanted" ]; then
    echo "build system: the packages are installed already ($PRETTY_NAME)"
    exit 0
fi

echo "build system: packages for $PRETTY_NAME from $ARCHIVE"
# Plain HTTP is enough: apt checks every index and package against the
# archive's signature (the keyring in the base image), and the base image
# has no CA certificates. A snapshot URL (https) needs them, and
# Acquire::Check-Valid-Until false for its old indexes.
cat >/etc/apt/apt.conf.d/90tavern <<EOF
Acquire::Check-Valid-Until "false";
Acquire::Retries "5";
EOF
rm -f /etc/apt/sources.list /etc/apt/sources.list.d/*.sources /etc/apt/sources.list.d/*.list
case "$ID" in
    ubuntu)
        cat >/etc/apt/sources.list.d/tavern.sources <<EOF
Types: deb
URIs: $ARCHIVE
Suites: $VERSION_CODENAME $VERSION_CODENAME-updates $VERSION_CODENAME-security
Components: main universe
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF
        ;;
    debian)
        cat >/etc/apt/sources.list.d/tavern.sources <<EOF
Types: deb
URIs: $ARCHIVE
Suites: $VERSION_CODENAME $VERSION_CODENAME-updates
Components: main
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg

Types: deb
URIs: $SECURITY_ARCHIVE
Suites: $VERSION_CODENAME-security
Components: main
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg
EOF
        ;;
    *) echo "build-system.sh: $PRETTY_NAME is neither Debian nor Ubuntu" >&2; exit 1 ;;
esac
apt-get update
# shellcheck disable=SC2086 # one word per package
apt-get install -y --no-install-recommends $wanted
apt-get clean
stamp_of "$PACKAGES" >/var/lib/tavern-packages
[ "$WITH_TESTS" != 1 ] || stamp_of "$TEST_PACKAGES" >/var/lib/tavern-test-packages
