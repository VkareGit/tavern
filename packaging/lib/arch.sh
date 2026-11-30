# SPDX-License-Identifier: GPL-3.0-or-later
# A fresh Arch Linux system without root, for packaging/aur/clean-build and
# packaging/ci/try-gate; sourced after packaging/lib/common.sh. The system
# is Arch's official bootstrap tarball, unpacked under
# build/packaging/systems and entered with common.sh's system_root and
# system_user (bubblewrap in a user namespace).

# Arch Linux's bootstrap tarball of 2026.11.01; the SHA-256 is the one in
# https://archive.archlinux.org/iso/2026.11.01/sha256sums.txt (read
# 2026-11-30).
ARCH_BOOTSTRAP_URL=https://archive.archlinux.org/iso/2026.11.01/archlinux-bootstrap-2026.11.01-x86_64.tar.zst
ARCH_BOOTSTRAP_SHA256=655bc99849b80859173fa39338a6c910185e952173f6a1a61526cfa34ab8339c
# Arch's own CDN-backed mirror (https://archlinux.org/mirrors/); callers log
# every installed version. A dated https://archive.archlinux.org/repos/YYYY/MM/DD
# gives a fixed set instead.
ARCH_MIRROR="${ARCH_MIRROR:-https://geo.mirror.pkgbuild.com}"

# arch_unpack NAME LOG: a fresh SYSTEMS/NAME from the pinned tarball, with
# pacman pointed at ARCH_MIRROR and its keyring made.
arch_unpack() {
    # fetch (common.sh) sets its own globals, name among them, so these
    # have names of their own.
    arch_system="$1" arch_log="$2"
    fetch "$ARCH_BOOTSTRAP_URL" "$ARCH_BOOTSTRAP_SHA256" "$(basename "$ARCH_BOOTSTRAP_URL")"
    system_delete "$arch_system"
    workdir_claim --by "$PKG_BY" --within "$SYSTEMS" "$SYSTEMS/$arch_system"
    # As the namespace's root, which can fill the tarball's read-only
    # directories (/etc/ca-certificates/extracted/cadir); it holds one
    # directory, root.x86_64, whose content is the system.
    as_mapped_root tar -xf "$FETCHED" -C "$WORKDIR" --strip-components=1 --numeric-owner \
        --exclude='root.x86_64/dev/*' >>"$arch_log" 2>&1 || fail "cannot unpack $(basename "$FETCHED"); see $arch_log"
    [ -x "$WORKDIR/usr/bin/pacman" ] || fail "$(basename "$FETCHED") did not unpack into a system with pacman"
    system_root "$arch_system" --setenv MIRROR "$ARCH_MIRROR" -- /bin/sh -c '
        set -eu
        echo "Server = $MIRROR/\$repo/os/\$arch" >/etc/pacman.d/mirrorlist
        # No mount table to measure free space in the namespace.
        sed -i "s/^CheckSpace/#CheckSpace/" /etc/pacman.conf
        pacman-key --init
        pacman-key --populate archlinux' >>"$arch_log" 2>&1 || fail "cannot prepare pacman in $arch_system; see $arch_log"
}

# tree_snapshot DIR [REV [PATHS]]: a git clone of this checkout in DIR (new
# or empty) whose HEAD is one commit made in the clone (never in this
# checkout) and holding:
#   - without REV: every file git sees in the working tree now (tracked or
#     new, not ignored);
#   - with REV alone: the commit REV as it is;
#   - with REV and PATHS (space-separated paths): REV, with those paths as
#     they are in the working tree now, the rest as REV has it; for trying
#     one change while other changes in the working tree are unfinished.
# Sets SNAPSHOT_WHAT.
tree_snapshot() {
    dir="$1" rev="${2:-}" paths="${3:-}"
    git clone --quiet --no-hardlinks --no-checkout "$ROOT" "$dir"
    if [ -n "$rev" ]; then
        commit="$(git -C "$ROOT" rev-parse --verify --quiet "$rev^{commit}")" || fail "$rev is not a commit"
        git -C "$dir" checkout --quiet --detach "$commit"
        SNAPSHOT_WHAT="commit $commit"
        [ -n "$paths" ] || return 0
        # shellcheck disable=SC2086 # one path per word
        (cd "$ROOT" && git ls-files -z --cached --others --exclude-standard -- $paths) | snapshot_copy "$dir"
        SNAPSHOT_WHAT="commit $commit with $paths from the working tree"
    else
        # The clone's index starts at HEAD, so files deleted in the working
        # tree are deleted in the commit too.
        (cd "$ROOT" && git ls-files -z --cached --others --exclude-standard) | snapshot_copy "$dir"
        SNAPSHOT_WHAT="the working tree"
    fi
    git -C "$dir" add -A
    git -C "$dir" -c user.name="snapshot" -c user.email="snapshot@localhost" \
        commit --quiet --allow-empty -m "The working tree as it was"
}

# Copies the NUL-separated paths on stdin (relative to ROOT; missing ones
# skipped) into DIR.
snapshot_copy() {
    (cd "$ROOT" && xargs -0 sh -c 'for f; do [ -e "$f" ] || [ -L "$f" ] || continue; printf "%s\0" "$f"; done' sh) |
        (cd "$ROOT" && tar --null --no-recursion -T - -cf -) | tar -xf - -C "$1"
}
