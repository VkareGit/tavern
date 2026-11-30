#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""List the layers of a container image in OCI image layout, in order.

  oci.py layers DIR     DIR is an unpacked OCI image layout (oci-layout,
                        index.json, blobs/sha256/...); prints the path of
                        each layer blob, bottom first, one per line
  oci.py token IMAGE    reads a Docker registry token response on standard
                        input and prints the token (for library/IMAGE pulls)

Every blob read is hashed and compared with the digest that names it, so a
layer is listed only when the chain index -> manifest -> layer holds. Written
from the OCI Image Format Specification (image-layout.md, image-index.md,
manifest.md): https://github.com/opencontainers/image-spec
Run with python3 -I: DIR is downloaded data.
"""

import hashlib
import json
import os
import sys

MANIFEST_TYPES = {
    "application/vnd.oci.image.manifest.v1+json",
    "application/vnd.docker.distribution.manifest.v2+json",
}
INDEX_TYPES = {
    "application/vnd.oci.image.index.v1+json",
    "application/vnd.docker.distribution.manifest.list.v2+json",
}


def fail(message):
    print(f"oci.py: {message}", file=sys.stderr)
    sys.exit(1)


def blob_path(root, digest):
    algorithm, _, value = digest.partition(":")
    if algorithm != "sha256" or len(value) != 64 or not all(c in "0123456789abcdef" for c in value):
        fail(f"unsupported digest {digest!r}")
    return os.path.join(root, "blobs", "sha256", value)


def checked_blob(root, digest):
    path = blob_path(root, digest)
    sha = hashlib.sha256()
    try:
        with open(path, "rb") as blob:
            for chunk in iter(lambda: blob.read(1 << 20), b""):
                sha.update(chunk)
    except OSError as error:
        fail(f"cannot read {path}: {error}")
    if "sha256:" + sha.hexdigest() != digest:
        fail(f"{path} does not hash to its name")
    return path


def read_json(path):
    try:
        with open(path, "rb") as file:
            return json.load(file)
    except (OSError, ValueError) as error:
        fail(f"cannot read {path}: {error}")


def amd64_manifest(root, index):
    for entry in index.get("manifests", []):
        media = entry.get("mediaType")
        platform = entry.get("platform") or {}
        if platform and (platform.get("architecture"), platform.get("os")) != ("amd64", "linux"):
            continue
        if media in INDEX_TYPES:
            return amd64_manifest(root, read_json(checked_blob(root, entry["digest"])))
        if media in MANIFEST_TYPES:
            return read_json(checked_blob(root, entry["digest"]))
    fail("no linux/amd64 image manifest in the index")


def layers(root):
    if read_json(os.path.join(root, "oci-layout")).get("imageLayoutVersion") != "1.0.0":
        fail("not an OCI image layout 1.0.0")
    manifest = amd64_manifest(root, read_json(os.path.join(root, "index.json")))
    found = manifest.get("layers") or fail("the manifest lists no layers")
    for layer in found:
        print(checked_blob(root, layer["digest"]))


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "layers":
        layers(sys.argv[2])
    elif len(sys.argv) == 3 and sys.argv[1] == "token":
        try:
            print(json.load(sys.stdin)["token"])
        except (ValueError, KeyError, TypeError):
            fail("the registry sent no token")
    else:
        fail("usage: oci.py layers DIR | oci.py token IMAGE")


if __name__ == "__main__":
    main()
