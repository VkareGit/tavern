# SPDX-License-Identifier: GPL-3.0-or-later
# Shared by bin/package-*: pinned downloads and the throwaway systems the
# packages are built and checked in. Sourced after ROOT is set.
#
# A "system" here is a distribution's own base image unpacked under
# build/packaging/systems/<name> and entered with bubblewrap
# (https://github.com/containers/bubblewrap, bwrap(1)) as its root file
# system: only that tree is visible, plus /proc, a fresh /dev and /tmp,
# the host's /etc/resolv.conf and whatever the caller binds in. No root is
# needed:
#   - system_root runs a command as root of the system, inside a user
#     namespace that maps the invoking user to root and their subordinate
#     ids (/etc/subuid, /etc/subgid; unshare(1) --map-auto) to the system's
#     other users, so the package manager can own files as _apt, polkitd...
#   - system_user runs a command as an ordinary user (the invoking user's
#     id) with nothing of the host but what is bound in.
# Files the package manager gave to other users belong, on the host, to a
# subordinate id; system_delete removes the tree from inside such a
# namespace, through tools/workdir.py like every other removal.

: "${ROOT:?packaging/lib/common.sh needs ROOT, the repository}"
. "$ROOT/packaging/pins.sh"
. "$ROOT/tools/workdir.sh"

PKG_BY="${PKG_BY:-bin/package}"
PKG_DIR="$ROOT/build/packaging"
DOWNLOADS="$PKG_DIR/downloads"
SYSTEMS="$PKG_DIR/systems"

step() { printf '\n== %s\n' "$*"; }
fail() { echo "$PKG_BY: $*" >&2; exit 1; }

# The packaging directory is a marked work directory under build/.
packaging_claim() {
    workdir_claim --by "$PKG_BY" --within "$ROOT/build" "$PKG_DIR"
    PKG_DIR="$WORKDIR"
    mkdir -p "$DOWNLOADS" "$SYSTEMS"
}

sha256_of() { sha256sum "$1" | cut -d' ' -f1; }

# fetch URL SHA256 NAME: DOWNLOADS/NAME, downloaded once and checked every
# time it is used.
fetch() {
    url="$1" sum="$2" name="$3"
    file="$DOWNLOADS/$name"
    if [ ! -f "$file" ]; then
        echo "downloading $url" >&2
        curl -fL --retry 3 --proto '=https' -o "$file.part" "$url" || fail "cannot download $url"
        mv "$file.part" "$file"
    fi
    got="$(sha256_of "$file")"
    if [ "$got" != "$sum" ]; then
        rm -f "$file"
        fail "$name has SHA-256 $got, pinned is $sum; deleted it"
    fi
    FETCHED="$file"
}

# The Debian layer from the registry: an anonymous pull token, then the blob
# by its digest.
fetch_debian_layer() {
    name="debian-$DEBIAN_TAG.tar.gz"
    file="$DOWNLOADS/$name"
    if [ ! -f "$file" ]; then
        token="$(curl -fsS "https://auth.docker.io/token?service=registry.docker.io&scope=repository:$DEBIAN_IMAGE:pull" |
            python3 -I "$ROOT/packaging/lib/oci.py" token "$DEBIAN_IMAGE")" || fail "no registry token for $DEBIAN_IMAGE"
        echo "downloading $DEBIAN_IMAGE:$DEBIAN_TAG layer $DEBIAN_LAYER" >&2
        curl -fL --retry 3 -H "Authorization: Bearer $token" -o "$file.part" \
            "https://registry-1.docker.io/v2/$DEBIAN_IMAGE/blobs/$DEBIAN_LAYER" || fail "cannot download the Debian layer"
        mv "$file.part" "$file"
    fi
    got="sha256:$(sha256_of "$file")"
    [ "$got" = "$DEBIAN_LAYER" ] || { rm -f "$file"; fail "$name has digest $got, pinned is $DEBIAN_LAYER; deleted it"; }
    FETCHED="$file"
}

# Inside a user namespace that maps the subordinate ids (see above).
as_mapped_root() {
    unshare --user --map-root-user --map-auto --mount -- "$@"
}

# system_delete NAME: removes SYSTEMS/NAME (owned partly by subordinate ids).
system_delete() {
    [ -e "$SYSTEMS/$1" ] || return 0
    as_mapped_root python3 -I "$ROOT/tools/workdir.py" delete --by "$PKG_BY" --within "$SYSTEMS" "$SYSTEMS/$1" >/dev/null ||
        fail "cannot remove $SYSTEMS/$1"
}

# system_unpack NAME KIND FILE: a fresh SYSTEMS/NAME from a base image.
# KIND: tar (a root file system tarball) or oci (an OCI image layout
# archive, layers applied in order). Device nodes are skipped: bwrap gives
# the system a /dev of its own.
system_unpack() {
    name="$1" kind="$2" image="$3"
    system_delete "$name"
    workdir_claim --by "$PKG_BY" --within "$SYSTEMS" "$SYSTEMS/$name"
    target="$WORKDIR"
    case "$kind" in
        tar)
            tar -xf "$image" -C "$target" --no-same-owner --no-same-permissions --exclude='./dev/*' --exclude='dev/*' ;;
        oci)
            [ ! -e "$SYSTEMS/.layout-$name" ] || workdir_delete --by "$PKG_BY" --within "$SYSTEMS" "$SYSTEMS/.layout-$name"
            workdir_claim --by "$PKG_BY" --within "$SYSTEMS" "$SYSTEMS/.layout-$name"
            layout="$WORKDIR"
            tar -xf "$image" -C "$layout" --no-same-owner
            layers="$(python3 -I "$ROOT/packaging/lib/oci.py" layers "$layout")" || fail "$image is not a usable OCI image"
            for layer in $layers; do
                tar -xf "$layer" -C "$target" --no-same-owner --exclude='./dev/*' --exclude='dev/*'
            done
            workdir_delete --by "$PKG_BY" --within "$SYSTEMS" "$layout" ;;
        *) fail "system_unpack: unknown kind $kind" ;;
    esac
    # The marker file of tools/workdir.py stays at the top; the system does
    # not see it as anything but a file in /.
    [ -x "$target/bin/sh" ] || [ -L "$target/bin" ] || fail "$image did not unpack into a system with /bin/sh"
}

# The bwrap arguments every system gets.
system_base_args() {
    printf '%s\n' --bind "$SYSTEMS/$1" / --proc /proc --dev /dev --perms 1777 --tmpfs /tmp \
        --ro-bind /etc/resolv.conf /etc/resolv.conf --unshare-pid --unshare-ipc --unshare-uts \
        --die-with-parent --clearenv --setenv PATH /usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
        --setenv LANG C.UTF-8
}

# system_root NAME [bwrap options...] -- COMMAND...
system_root() {
    name="$1"
    shift
    # shellcheck disable=SC2046 # one bwrap argument per line, none with spaces
    as_mapped_root bwrap $(system_base_args "$name") --setenv HOME /root "$@"
}

# system_user NAME [bwrap options...] -- COMMAND...: the invoking user's id,
# no capabilities, its own user namespace.
system_user() {
    name="$1"
    shift
    # shellcheck disable=SC2046
    bwrap --unshare-user --uid "$(id -u)" --gid "$(id -g)" $(system_base_args "$name") "$@"
}
