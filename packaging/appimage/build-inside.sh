#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds Tavern's AppImage inside the build system, Debian 13 or Ubuntu 26.04
# (bin/package-appimage --base; it runs this as root of that system, with
# the checkout read-only at /src, the work directory at /work and the pinned
# tools at /tools, after packaging/lib/build-system.sh installed the
# packages). Nothing outside /work is written.
#
# Sources of the facts used here:
#   - AppImage layout (AppDir, AppRun, the .desktop file and icon at the top):
#     https://docs.appimage.org/reference/appdir.html
#   - linuxdeploy and its Qt plugin (what they copy, QML_SOURCES_PATHS,
#     EXTRA_PLATFORM_PLUGINS, EXTRA_QT_MODULES, --deploy-deps-only):
#     https://github.com/linuxdeploy/linuxdeploy/wiki and
#     https://github.com/linuxdeploy/linuxdeploy-plugin-qt (README)
#   - appimagetool --runtime-file: https://github.com/AppImage/appimagetool
#   - APPIMAGE_EXTRACT_AND_RUN (tools started without FUSE):
#     https://github.com/AppImage/type2-runtime (README)
#   - the program's layout: pkgbuild/PKGBUILD (stubs/ and libtavern-login.so
#     beside the program, which src/engine/programdir.h finds through
#     /proc/self/exe)
set -eu

: "${TAVERN_VERSION:?}"
SRC=/src
WORK=/work
export DEBIAN_FRONTEND=noninteractive

step() { printf '\n== %s\n' "$*"; }

# The build's packages are installed before this runs
# (packaging/lib/build-system.sh, from the base's own archive); the exact
# version of every package installed is written next to the AppImage
# (build-packages.txt).
# The tools run unpacked (no FUSE here) and keep their scratch in /work.
export TMPDIR="$WORK/tmp" APPIMAGE_EXTRACT_AND_RUN=1 NO_CLEANUP=1
mkdir -p "$TMPDIR"
. /etc/os-release
echo "build system: $PRETTY_NAME; Qt: $(qmake6 -query QT_VERSION), glibc: $(ldd --version | head -n 1 | sed 's/.* //'), compiler: $(g++ -dumpfullversion)"
mkdir -p "$WORK/out"
dpkg-query -W -f '${Package} ${Version}\n' | sort >"$WORK/out/build-packages.txt"

step "build the program"
rm -rf "$WORK/build" "$WORK/AppDir" "$TMPDIR/stubs"
mkdir -p "$WORK/build"
cd "$WORK/build"
# The program, the libraries it links and the login library it loads; no
# tests (as pkgbuild/PKGBUILD). Warnings are errors here too (common.pri),
# with each base's own compiler defaults (Ubuntu's defines _FORTIFY_SOURCE,
# which marks fchown() and similar calls warn_unused_result).
qmake6 "$SRC/tavern.pro"
make -j"$(nproc)" sub-src-cli-make_first
built="$(./tavern version)"
[ "$built" = "tavern $TAVERN_VERSION" ] || { echo "the program says '$built', expected tavern $TAVERN_VERSION" >&2; exit 1; }

# A synthetic build for the check's `tavern plan` (tests/synthetictool,
# the same bytes on every machine), so the check needs no recording of
# Blizzard's servers. Older trees without the generator have none; the check
# then uses a recording if one is there.
rm -rf "$WORK/out/synthetic"
if [ -f "$SRC/tests/synthetictool/synthetictool.pro" ]; then
    step "build the synthetic build generator"
    mkdir -p tests/synthetic tests/synthetictool
    if (cd tests/synthetic && qmake6 "$SRC/tests/synthetic/synthetic.pro" && make -j"$(nproc)") >"$WORK/out/synthetic.log" 2>&1 &&
        (cd tests/synthetictool && qmake6 "$SRC/tests/synthetictool/synthetictool.pro" && make -j"$(nproc)") >>"$WORK/out/synthetic.log" 2>&1 &&
        ./tests/synthetictool/tavern-synthetic-build --out "$WORK/out/synthetic" --base-only; then
        echo "synthetic build for the check: $(ls "$WORK/out/synthetic")"
    else
        # Not part of the image: the check then plans from a recording, or
        # says it could not.
        tail -n 20 "$WORK/out/synthetic.log"
        echo "the synthetic build generator did not build or run; the image is made without it"
        rm -rf "$WORK/out/synthetic"
    fi
fi

# Which Chromium the bundled Qt WebEngine is (qtwebenginecoreglobal.h,
# qWebEngineChromiumVersion and qWebEngineChromiumSecurityPatchVersion,
# Qt 6.3 and later): the login page runs on it.
cat >"$TMPDIR/chromium.cpp" <<'EOF'
#include <QtWebEngineCore/qtwebenginecoreglobal.h>
#include <cstdio>
int main() { std::printf("Chromium %s, security fixes up to %s\n", qWebEngineChromiumVersion(), qWebEngineChromiumSecurityPatchVersion()); }
EOF
g++ -std=c++17 -fPIC -o "$TMPDIR/chromium" "$TMPDIR/chromium.cpp" $(pkgconf --cflags --libs Qt6WebEngineCore)
WEBENGINE="Qt WebEngine $(qmake6 -query QT_VERSION): $("$TMPDIR/chromium")"
echo "$WEBENGINE"

step "build the stand-ins"
# stubs/build writes only under build/, pkgbuild/src or $TMPDIR (/work/tmp here).
"$SRC/stubs/build" --strict --out "$TMPDIR/stubs"

step "assemble the AppDir"
APPDIR="$WORK/AppDir"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/share/applications" "$APPDIR/usr/share/licenses/tavern"
install -m755 tavern "$APPDIR/usr/bin/tavern"
install -m755 libtavern-login.so "$APPDIR/usr/bin/libtavern-login.so"
install -m644 "$SRC/LICENSE" "$APPDIR/usr/share/licenses/tavern/LICENSE"
install -m644 "$SRC/pkgbuild/tavern.desktop" "$APPDIR/usr/share/applications/tavern.desktop"
# The login's own entry and D-Bus service file (src/login) are not put in
# the image: the host never reads the image's usr/share, their Exec lines
# name `tavern` and /usr/bin/tavern, which an image does not provide, and an
# integration tool that copied them out would install a login entry that
# fails. Tavern writes both itself, with the image's path, into the
# person's data directory when its "Send browser logins to Tavern" button
# is pressed (src/login/appimageentry.h).
icons="$SRC/design/icon"
install -Dm644 "$icons/tavern.svg" "$APPDIR/usr/share/icons/hicolor/scalable/apps/tavern.svg"
for size in 16 24 32 48 64 128 256 512; do
    install -Dm644 "$icons/tavern-$size.png" "$APPDIR/usr/share/icons/hicolor/${size}x${size}/apps/tavern.png"
done

step "copy the libraries (linuxdeploy with its Qt plugin)"
# The Qt plugin finds the QML modules the window imports by scanning its QML
# sources; WebEngine (QtWebEngineProcess, its resources and locales) comes
# with libQt6WebEngineCore, which libtavern-login.so links. Wayland and
# offscreen are platform plugins Qt loads by name, so they are named here;
# xcb is always copied.
export QML_SOURCES_PATHS="$SRC/src/app/qml:$SRC/src/login/qml"
export QMAKE=/usr/bin/qmake6
# The Wayland plugin's file names changed between Qt versions, so they are
# taken from what this Qt has.
platforms="$(qmake6 -query QT_INSTALL_PLUGINS)/platforms"
extra="libqoffscreen.so"
for plugin in "$platforms"/libqwayland*.so; do
    [ -e "$plugin" ] && extra="$extra;$(basename "$plugin")"
done
echo "platform plugins besides xcb: $extra"
export EXTRA_PLATFORM_PLUGINS="$extra"
export EXTRA_QT_MODULES="svg"
cp /tools/linuxdeploy /tools/linuxdeploy-plugin-qt "$TMPDIR/"
chmod +x "$TMPDIR/linuxdeploy" "$TMPDIR/linuxdeploy-plugin-qt"
PATH="$TMPDIR:$PATH" "$TMPDIR/linuxdeploy" --appdir "$APPDIR" \
    --executable "$APPDIR/usr/bin/tavern" \
    --deploy-deps-only "$APPDIR/usr/bin/libtavern-login.so" \
    --desktop-file "$APPDIR/usr/share/applications/tavern.desktop" \
    --icon-file "$icons/tavern-256.png" --icon-filename tavern \
    --plugin qt

# Since Qt 6.10 the Wayland platform plugin is one file, libqwayland.so, and
# the Qt plugin copies it without the plugins it loads to draw a window (the
# shell integration, xdg-shell among them, the decorations and the graphics
# integration); they are copied here, and linuxdeploy brings their libraries.
plugins="$(qmake6 -query QT_INSTALL_PLUGINS)"
for kind in wayland-shell-integration wayland-decoration-client wayland-graphics-integration-client; do
    [ -d "$plugins/$kind" ] || continue
    mkdir -p "$APPDIR/usr/plugins/$kind"
    for plugin in "$plugins/$kind"/*.so; do
        install -m755 "$plugin" "$APPDIR/usr/plugins/$kind/"
        set -- "$@" --deploy-deps-only "$APPDIR/usr/plugins/$kind/$(basename "$plugin")"
    done
done
[ $# -eq 0 ] || PATH="$TMPDIR:$PATH" "$TMPDIR/linuxdeploy" --appdir "$APPDIR" "$@"
echo "Wayland plugins: $(cd "$APPDIR/usr/plugins" && ls -d wayland-* 2>/dev/null | tr '\n' ' ')"

# The stand-ins last: linuxdeploy rewrites the run path of every library it
# finds, and these are loaded into the game, not into Tavern, exactly as
# stubs/build made them (manifest.json lists them).
mkdir -p "$APPDIR/usr/bin/stubs/lib"
install -m644 "$TMPDIR/stubs/manifest.json" "$TMPDIR/stubs/dllmap.xml" "$APPDIR/usr/bin/stubs/"
install -m755 "$TMPDIR/stubs"/lib/*.so "$APPDIR/usr/bin/stubs/lib/"

step "what the AppImage needs of the system"
# The newest symbol versions any file inside asks of the system's C library
# and C++ library (objdump -T: the dynamic symbols with their versions); a
# machine whose glibc is older cannot run it. The C++ library is the
# system's only when linuxdeploy did not copy one.
elves="$(find "$APPDIR" -type f \( -name '*.so*' -o -perm -u+x \) -exec sh -c 'head -c 4 "$1" | grep -q ELF' _ {} \; -print)"
newest() { for elf in $elves; do objdump -T "$elf" 2>/dev/null; done | grep -o "$1"'_[0-9][0-9.]*' | sort -u -V | tail -n 1; }
GLIBC_NEEDED="$(newest GLIBC)"
echo "newest glibc symbol asked for: $GLIBC_NEEDED"
if [ -e "$APPDIR/usr/lib/libstdc++.so.6" ]; then
    echo "the C++ library is inside the AppImage"
else
    echo "newest libstdc++ symbol asked of the system: $(newest GLIBCXX)"
fi
echo "$GLIBC_NEEDED" >"$WORK/out/glibc-needed"
printf '%s\n%s\n' "$PRETTY_NAME" "$WEBENGINE" >"$WORK/out/build-base"
# The libraries the system must provide: every NEEDED entry of every file
# inside that no file inside provides (readelf -d).
for elf in $elves; do readelf -d "$elf" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; done | sort -u >"$TMPDIR/needed"
find "$APPDIR" -name '*.so*' -printf '%f\n' | sort -u >"$TMPDIR/inside"
comm -23 "$TMPDIR/needed" "$TMPDIR/inside" >"$WORK/out/host-libraries.txt"
echo "libraries the system must provide: $(tr '\n' ' ' <"$WORK/out/host-libraries.txt")"
echo "bundled libraries: $(find "$APPDIR/usr/lib" -maxdepth 1 -name '*.so*' | wc -l); Qt plugins: $(find "$APPDIR/usr/plugins" -name '*.so' | wc -l)"
ls "$APPDIR/usr/plugins"

step "make the AppImage"
mkdir -p "$WORK/out"
OUT="$WORK/out/Tavern-$TAVERN_VERSION-x86_64.AppImage"
rm -f "$OUT"
cp /tools/appimagetool "$TMPDIR/appimagetool"
chmod +x "$TMPDIR/appimagetool"
ARCH=x86_64 "$TMPDIR/appimagetool" --no-appstream --runtime-file /tools/runtime "$APPDIR" "$OUT"
echo "made $OUT ($(du -h "$OUT" | cut -f1))"
