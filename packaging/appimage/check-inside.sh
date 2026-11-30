#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs inside a clean system as an ordinary user (packaging/appimage/check
# starts it): the AppImage is /opt/Tavern.AppImage, a synthetic or recorded
# build is /opt/fixtures (empty when there is none), the libraries it expects of the system are listed in
# /opt/host-libraries.txt, HOME is an empty directory of this run. Prints what it
# shows and exits non-zero on the first thing that does not hold.
#
# Without FUSE in the namespace the AppImage cannot mount itself; it is run
# the two ways the type2 runtime offers without FUSE (its README,
# https://github.com/AppImage/type2-runtime): --appimage-extract-and-run
# for the first start, then the unpacked tree (--appimage-extract) for the
# rest, both through the same AppRun a mounted image starts.
set -eu

APPIMAGE=/opt/Tavern.AppImage
FIXTURES=/opt/fixtures
fail() { echo "FAIL: $*"; exit 1; }
ok() { echo "ok: $*"; }

. /etc/os-release
echo "system: $PRETTY_NAME, glibc $(getconf GNU_LIBC_VERSION | sed 's/glibc //'), user $(id -u), HOME $HOME"
# Nothing of the host: no Qt, no OpenSSL development files, no compiler.
for lib in /usr/lib/libQt6Core.so.6 /usr/lib64/libQt6Core.so.6 /usr/lib/x86_64-linux-gnu/libQt6Core.so.6; do
    [ ! -e "$lib" ] || fail "this system has $lib; it is not clean"
done
if command -v qmake6 >/dev/null 2>&1 || command -v cc >/dev/null 2>&1; then
    fail "this system has qmake6 or a compiler; it is not clean"
fi
ok "no Qt and no compiler in this system"
missing=""
while read -r soname; do
    ldconfig -p 2>/dev/null | grep -q "^[[:space:]]*$soname " || [ -e "/usr/lib64/$soname" ] || [ -e "/usr/lib/x86_64-linux-gnu/$soname" ] ||
        missing="$missing $soname"
done </opt/host-libraries.txt
[ -z "$missing" ] || fail "the system lacks:$missing"
ok "the $(wc -l </opt/host-libraries.txt) libraries the AppImage expects of a desktop are all here"

export XDG_CONFIG_HOME="$HOME/config" XDG_DATA_HOME="$HOME/data" XDG_CACHE_HOME="$HOME/cache" XDG_STATE_HOME="$HOME/state"
export TMPDIR="$HOME/tmp"
mkdir -p "$TMPDIR"

echo "\$ Tavern.AppImage --appimage-extract-and-run --version"
# The build measured the newest glibc symbol version the AppImage asks for
# (GLIBC_NEEDED, e.g. GLIBC_2.43). On an older glibc it must fail to start,
# and for exactly that reason: that is shown, and the check ends with 3.
have="$(getconf GNU_LIBC_VERSION | sed 's/glibc //')"
need="${GLIBC_NEEDED#GLIBC_}"
older="$(printf '%s\n%s\n' "$have" "$need" | sort -V | head -n 1)"
if [ "$older" != "$need" ]; then
    out="$(APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" --version 2>&1)" && fail "it started although glibc $have is older than $need: $out"
    printf '%s\n' "$out" | head -n 3
    printf '%s' "$out" | grep -q "version \`GLIBC_$need' not found" || fail "it did not start, and not for the glibc version"
    echo "EXPECTED: does not run here: this system's glibc $have is older than the $need the AppImage needs (the loader says so above)"
    exit 3
fi
version="$(APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" --version)" || fail "the AppImage does not start"
echo "$version"
case "$version" in "tavern "*) ok "the AppImage starts: $version" ;; *) fail "unexpected version line '$version'" ;; esac

cd "$HOME"
"$APPIMAGE" --appimage-extract >/dev/null || fail "the AppImage does not unpack"
APPRUN="$HOME/squashfs-root/AppRun"
PROGRAM_DIR="$HOME/squashfs-root/usr/bin"
tavern() { echo "\$ tavern $*" >&2; "$APPRUN" "$@"; }

json="$(tavern folder --json)" || fail "tavern folder --json failed"
echo "$json"
stand_ins="$(printf '%s' "$json" | sed -n 's/.*"standIns":"\([^"]*\)".*/\1/p')"
[ "$stand_ins" = "$PROGRAM_DIR/stubs" ] || fail "the program looks for stand-ins in '$stand_ins', not $PROGRAM_DIR/stubs"
libraries="$(find "$stand_ins/lib" -name 'lib*.so' | wc -l)"
listed="$(grep -c '"file": "lib' "$stand_ins/manifest.json")"
[ "$libraries" -gt 0 ] && [ "$libraries" = "$listed" ] || fail "$stand_ins has $libraries libraries, its manifest lists $listed"
ok "tavern folder --json works with an empty HOME; stand-ins found beside the program: $libraries libraries, as the manifest lists"

if [ -n "$(ls -A "$FIXTURES" 2>/dev/null)" ]; then
    plan="$(tavern plan --region eu --locale enUS --fixtures "$FIXTURES" --json)" || fail "tavern plan failed"
    ok "tavern plan from the synthetic or recorded build: $(printf '%s' "$plan" | head -c 160)..."
else
    echo "SKIP: tavern plan: no synthetic or recorded build was given"
fi

# The login's way back: the image carries no system-directory copy of the
# login entry or its D-Bus service file (they would name /usr/bin/tavern);
# Tavern writes both with the image's path when its button is pressed
# (src/login/appimageentry.h, tested in tests/login). Removing them works
# from the image, and with nothing written there is nothing to remove.
for leftover in usr/share/applications/local.tavern.Login.desktop usr/share/dbus-1/services/local.tavern.Login.service; do
    [ ! -e "$HOME/squashfs-root/$leftover" ] || fail "the image carries $leftover"
done
removed="$(tavern login --remove-appimage-entry --json)" || fail "tavern login --remove-appimage-entry failed"
printf '%s' "$removed" | grep -q '"removed":\[\]' || fail "it removed something from an empty data folder: $removed"
ok "no login entry inside the image; tavern login --remove-appimage-entry runs: $removed"

status="$(tavern status --game-dir "$HOME/game" --json)" || fail "tavern status (asks Blizzard) failed"
echo "$status" | head -c 400
echo
printf '%s' "$status" | grep -q '"newest"\|"latest"\|"current"\|"version"' || fail "tavern status gave no version from Blizzard"
ok "tavern status asked Blizzard's version service over HTTPS"

dry="$(tavern install --dry-run --game-dir "$HOME/game" --store "$HOME/store" --json 2>&1 | tail -n 1)" || fail "tavern install --dry-run failed: $dry"
echo "$dry" | head -c 400
echo
ok "tavern install --dry-run asked Blizzard and planned the install"

echo "\$ tavern open (offscreen, 8 seconds)"
status=0
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software timeout 8 "$APPRUN" open --game-dir "$HOME/game" --store "$HOME/store" \
    --home "$HOME/game-home" --settings "$HOME/open-settings.json" --patch-url http://127.0.0.1:9 >"$HOME/open.log" 2>&1 || status=$?
sed 's/^/    /' "$HOME/open.log" | head -n 40
[ "$status" = 124 ] || fail "tavern open did not stay up offscreen (status $status)"
if grep -E 'logging in is not available|is not installed|Cannot load library|Could not find the Qt platform plugin|failed to load component|QQmlApplicationEngine failed' "$HOME/open.log"; then
    fail "the window logged a missing part"
fi
ok "tavern open stayed up offscreen for 8 s with the login library and no missing QML module or plugin"

# The image installs itself (src/selfinstall): run as the downloaded file
# (the runtime sets APPIMAGE to /opt/Tavern.AppImage), then from the
# installed copy, then removed by that copy. Without FUSE here every start
# is --appimage-extract-and-run's way (APPIMAGE_EXTRACT_AND_RUN=1), which
# the entries then carry too. Everything Tavern may write for it is listed
# before and after: nothing of it may stay.
mkdir -p "$HOME/.local/bin"
mine() {
    for place in "$HOME/.local" "$XDG_DATA_HOME" "$XDG_STATE_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"; do
        [ ! -e "$place" ] || find "$place" | sort
    done
}
mine >"$HOME/tree-before.txt"
export PATH="$HOME/.local/bin:$PATH"
status="$(APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" self-status --json)" || fail "self-status failed"
printf '%s' "$status" | grep -q '"offer":"install"' || fail "a downloaded image is not offered to install: $status"
installed="$(APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" self-install --json)" || fail "self-install failed: $installed"
echo "$installed" | head -c 600
echo
COPY="$HOME/.local/lib/tavern/Tavern.AppImage"
[ -x "$COPY" ] || fail "no executable copy at $COPY"
# (sha256sum: Fedora's base image has no cmp.)
[ "$(sha256sum <"$COPY")" = "$(sha256sum <"$APPIMAGE")" ] || fail "the copy differs from the image"
ENTRY="$XDG_DATA_HOME/applications/tavern.desktop"
[ -f "$ENTRY" ] || fail "no launcher entry $ENTRY"
grep -q "^Exec=env APPIMAGE_EXTRACT_AND_RUN=1 $COPY\$" "$ENTRY" || fail "the entry does not start the copy: $(grep '^Exec=' "$ENTRY")"
for icon in 16x16/apps/tavern.png 256x256/apps/tavern.png scalable/apps/tavern.svg; do
    [ -s "$XDG_DATA_HOME/icons/hicolor/$icon" ] || fail "no icon $icon"
done
[ -f "$XDG_DATA_HOME/applications/local.tavern.Login.desktop" ] || fail "no login entry"
[ "$(readlink "$HOME/.local/bin/tavern")" = "$COPY" ] || fail "no tavern command in ~/.local/bin"
# Kept for desktop-file-validate on the machine that runs the check (the
# check systems stay without it).
mkdir -p "$HOME/check-out"
cp "$ENTRY" "$HOME/check-out/tavern.desktop"
cp "$XDG_DATA_HOME/applications/local.tavern.Login.desktop" "$HOME/check-out/local.tavern.Login.desktop"
ok "self-install: the copy, the launcher entry, $(find "$XDG_DATA_HOME/icons" -type f | wc -l) icons, the login entry and the command"

# The shell function tavern above is the unpacked image; from here on
# `tavern` is the link in ~/.local/bin.
unset -f tavern
version="$(APPIMAGE_EXTRACT_AND_RUN=1 tavern version)" || fail "the installed copy does not start"
[ "$version" = "$(APPIMAGE_EXTRACT_AND_RUN=1 "$APPIMAGE" version)" ] || fail "the installed copy says '$version'"
status="$(APPIMAGE_EXTRACT_AND_RUN=1 tavern self-status --json)" || fail "self-status of the copy failed"
printf '%s' "$status" | grep -q '"kind":"installed-copy"' || fail "the copy does not know it is the installed one: $status"
printf '%s' "$status" | grep -q '"state":"installed"' || fail "the copy is not installed as recorded: $status"
ok "the installed copy runs ('tavern' from ~/.local/bin): $version, $(printf '%s' "$status" | sed -n 's/.*"offer":"\([a-z]*\)".*/offer: \1/p')"

removed="$(APPIMAGE_EXTRACT_AND_RUN=1 "$COPY" self-uninstall --json)" || fail "self-uninstall from the copy failed: $removed"
mine >"$HOME/tree-after.txt"
if [ "$(cat "$HOME/tree-before.txt")" != "$(cat "$HOME/tree-after.txt")" ]; then
    echo "before:"; cat "$HOME/tree-before.txt"; echo "after:"; cat "$HOME/tree-after.txt"
    fail "self-uninstall left something behind or removed something else (above)"
fi
ok "self-uninstall from the installed copy left the tree as it was before ($(wc -l <"$HOME/tree-after.txt") entries)"
echo "ALL CHECKS PASSED on $PRETTY_NAME"
