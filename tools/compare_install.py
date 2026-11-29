#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare a Linux game tree against the recorded OSX/enUS/Production manifest."""
import argparse
from collections import Counter
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import struct
import sys
import zlib

from verify_fixture_formats import FIXTURE, Reader, check, config, decode_blte

ROOT = Path(__file__).resolve().parents[1]
BUILD_CONFIG = "db9bf1be15b694c65a3d16cf89c85b75"
RESOURCES = "Hearthstone.app/Contents/Resources/"
DATA = "Bin/Hearthstone_Data/"
# Only these (destination, original CKey) pairs allow a second digest.
PATCHED = {
    (DATA + "Managed/System.dll", "8fc0eaf3f2f8b9bdfffe555543b3ceb7"):
        "d7712bd1bcfadf661abf32616b1d4a3b",
    (DATA + "Managed/blizzard.bgsclient.dll", "a37b625c593befbb69c379dbc4b9d5e0"):
        "6006b8ed5d81fa0f0a743febb112343a",
    (DATA + "Managed/mscorlib.dll", "a7fe39b6d297dbd7ba8bcb39a33929e7"):
        "9ce501613f4d7cc2e52d9912c054c7dc",
}


@dataclass(frozen=True)
class Entry:
    source: str
    digest: str
    size: int


def selected_entries(fixture):
    raw = (fixture / (BUILD_CONFIG + ".buildconfig")).read_bytes()
    check(hashlib.md5(raw).hexdigest() == BUILD_CONFIG, "Build config MD5 mismatch")
    build = config(raw)
    blob = (fixture / (build["install"][1] + ".install")).read_bytes()
    reader = Reader(decode_blte(blob, build["install"], build["install-size"], b"ZN"))
    check(reader.take(4) == b"IN\x01\x10", "Unsupported install manifest")
    tag_count, count = reader.integer(2), reader.integer(4)
    tags = {}
    for _ in range(tag_count):
        name = reader.string()
        reader.integer(2)  # Tag group
        check(name not in tags, f"Duplicate tag: {name}")
        tags[name] = reader.take((count + 7) // 8)
    masks = [tags[name] for name in ("OSX", "enUS", "Production")]
    for i in range(count):
        entry = Entry(reader.string(), reader.take(16).hex(), reader.integer(4))
        if all(mask[i // 8] & (0x80 >> (i % 8)) for mask in masks):
            yield entry
    check(not reader.remaining, "Trailing install manifest data")


def destination(source):
    if source.startswith(RESOURCES + "Data/"):
        return DATA + source.removeprefix(RESOURCES + "Data/")
    if source == RESOURCES + "PlayerIcon.icns":
        return DATA + "Resources/PlayerIcon.icns"
    if source.startswith(("Hearthstone.app/", "Hearthstone Beta Launcher.app/")):
        return None
    return source


def regular_files(root):
    with os.scandir(root) as entries:
        for entry in entries:
            if entry.is_dir(follow_symlinks=False):
                yield from regular_files(entry.path)
            elif entry.is_file(follow_symlinks=False):
                yield Path(entry.path)


def compare(install, fixture, list_paths):
    selected = sorted(selected_entries(fixture), key=lambda entry: entry.source)
    expected = {}
    for entry in selected:
        path = destination(entry.source)
        if path is not None:
            check(path not in expected, f"Destination collision: {path}")
            expected[path] = entry
        if list_paths:
            print("MANIFEST", entry.source, path or "-", entry.digest, entry.size, sep="\t")
    print(f"manifest selected={len(selected)} unique_keys={len({e.digest for e in selected})} "
          f"mapped={len(expected)} dropped={len(selected) - len(expected)}")

    counts = Counter()
    sizes = Counter()
    invalid = 0
    for file in sorted(regular_files(install)):
        path = file.relative_to(install).as_posix()
        entry = expected.pop(path, None)
        size = file.stat().st_size
        if entry is None:
            group = "added"
        else:
            with file.open("rb") as stream:
                digest = hashlib.file_digest(stream, "md5").hexdigest()
            if digest == entry.digest and size == entry.size:
                group = "unchanged"
            else:
                group = "changed"
                if digest != PATCHED.get((path, entry.digest)) or size != entry.size:
                    invalid += 1
                    print(f"INVALID\t{path}\texpected={entry.digest}/{entry.size}"
                          f"\tactual={digest}/{size}")
        counts[group] += 1
        sizes[group] += size
        if list_paths:
            print("FILE", group, path, size, sep="\t")
    for path in sorted(expected):
        print(f"MISSING\t{path}")
    for group in ("unchanged", "changed", "added"):
        print(f"{group} files={counts[group]} bytes={sizes[group]}")
    print(f"missing={len(expected)} invalid={invalid}")
    return int(bool(expected or invalid))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("install", nargs="?", type=Path, default=ROOT / "reference/game")
    parser.add_argument("--fixture", type=Path, default=FIXTURE,
                        help="recorded NGDP build directory")
    parser.add_argument("--list-paths", action="store_true",
                        help="emit tab-separated MANIFEST and FILE rows, including dropped paths")
    args = parser.parse_args()
    try:
        return compare(args.install, args.fixture, args.list_paths)
    except (OSError, ValueError, KeyError, struct.error, zlib.error) as error:
        print(f"Comparison failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
