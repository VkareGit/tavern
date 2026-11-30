#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify a recorded Hearthstone build offline, independently of Tavern's parsers.

    tools/verify_fixture_formats.py [BUILD_DIR ...]
    tools/verify_fixture_formats.py --all
    tools/verify_fixture_formats.py --write-expected BUILD_DIR

BUILD_DIR is a directory bin/record-fixtures wrote (<recordings>/<version>-
<region>, where <recordings> is $TAVERN_RECORDINGS or build/recordings; the
first recorded build when none is given), or one tests/synthetictool wrote
(tavern-synthetic-build). --all checks every directory under <recordings>
that has an index.json.

The format rules (TACT/NGDP as https://wowdev.wiki/TACT describes it, and
our own measurements of the recorded build) are checked by the code below for
any build: every recorded file still has the size and hashes index.json
gives, every key names the bytes it should, BLTE chunks and pages carry the
right checksums, keys rise, tags and masks have the right lengths, and so on.
The numbers that belong to one build (row counts, key ranges, sizes, the
selected file count) are measured the same way and compared with the
build's own expected.json, which lives beside its files. For a synthetic
build the generator wrote that file from what it built, so this script is
the independent reader that checks the generator (tests/generator).

--write-expected measures a build and writes its expected.json. It is the
file a person reviews when a new build is recorded (bin/watch-game-version
writes it, then shows the diff): Tavern's own parser tests
(tests/plan, everyRecordedBuild) compare their results with it, so the
numbers they are held to never come from the parsers they check.

Pure standard library. Exit status 0 when every build checked is consistent.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import zlib

RECORDED = Path(os.environ.get("TAVERN_RECORDINGS", Path(__file__).resolve().parents[1] / "build" / "recordings"))
# The first recorded build.
FIXTURE = RECORDED / "37.0.2.256589.255790-eu"
EXPECTED = "expected.json"
# The tags the install selects for macOS, English and the production client
# (src/engine/installlayout.h); the expected numbers of the selection are for these.
SELECTION = ["OSX", "enUS", "Production"]


def check(condition, message):
    if not condition:
        raise ValueError(message)


def md5(data):
    return hashlib.md5(data).digest()


class Reader:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def take(self, size):
        end = self.pos + size
        check(0 <= size and end <= len(self.data), f"Read past end at {self.pos}")
        result = self.data[self.pos:end]
        self.pos = end
        return result

    def integer(self, size):
        return int.from_bytes(self.take(size), "big")

    def string(self):
        end = self.data.find(b"\0", self.pos)
        check(end >= self.pos, f"Unterminated string at {self.pos}")
        return self.take(end - self.pos + 1)[:-1].decode("utf-8")

    @property
    def remaining(self):
        return len(self.data) - self.pos


def table(raw, key):
    lines = raw.decode().splitlines()
    schema = [s.split("!") for s in lines[0].split("|")]
    names = [name for name, _ in schema]
    check(len(set(names)) == len(names), "Duplicate BPSV column")
    rows = {}
    for line in lines[1:]:
        if not line or line.startswith("#"):
            continue
        cells = line.split("|")
        row = dict(zip(names, cells, strict=True))
        for (_, spec), cell in zip(schema, cells):
            if not cell:
                continue
            kind, width = spec.upper().split(":")
            if kind == "HEX":
                check(re.fullmatch(r"[0-9a-fA-F]+", cell) and len(cell) == 2 * int(width),
                      f"Invalid hex field {cell}")
            elif kind == "DEC":
                check(re.fullmatch(r"[0-9]+", cell) and int(cell) < 1 << (8 * int(width)),
                      f"Invalid decimal field {cell}")
            else:
                check(kind == "STRING", f"Unexpected field type {kind}")
        check(row[key] and row[key] not in rows, f"Ambiguous {key}")
        rows[row[key]] = row
    return rows


def config(raw):
    fields = {}
    for line in raw.decode().splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        name, values = line.split("=", 1)
        name = name.strip()
        check(name and name not in fields, f"Ambiguous config field {name}")
        fields[name] = values.split()
    return fields


def read_capture(build_dir, measured):
    meta = json.loads((build_dir / "index.json").read_text())
    files, urls, records = {}, {}, {}
    for record in meta["files"]:
        blob = (build_dir / record["file"]).read_bytes()
        role = record["role"]
        check(len(blob) == record["size"] and md5(blob).hex() == record["md5"]
              and hashlib.sha256(blob).hexdigest() == record["sha256"], f"Capture changed: {record['file']}")
        files.setdefault(role, blob)
        urls.setdefault(role, record["url"])
        records.setdefault(role, []).append((record, blob))
    # The seven responses of the first recording, plus the objects of a few
    # selected files that bin/record-fixtures adds (any number of each).
    base = {"versions", "cdns", "build config", "CDN config", "encoding table", "install manifest", "archive index"}
    selected = {"selected archive index", "selected archive range", "selected loose object", "loose object index"}
    check(set(files) & base == base and set(files) <= base | selected, "Wrong capture inventory")
    for role in ("versions", "cdns"):
        check(urls[role].endswith(f"/hsb/{role}"), f"{role} URL {urls[role]}")
    for role in ("versions", "cdns"):
        seqn = [line for line in files[role].decode().splitlines() if line.startswith("## seqn = ")]
        check(len(seqn) == 1, f"{role}: no single seqn line")
        measured[f"{role}_bytes"] = len(files[role])
        measured[f"{role}_seqn"] = int(seqn[0].split("=")[1])
    versions = table(files["versions"], "Region")
    cdns = table(files["cdns"], "Name")
    measured["versions_rows"], measured["cdns_rows"] = len(versions), len(cdns)
    region = meta["region"]
    check(region in versions and region in cdns, f"Region {region} missing from the tables")
    v, cdn = versions[region], cdns[region]
    check(meta["product"] == "hsb" and v["BuildId"] == meta["build_id"] and v["VersionsName"] == meta["version"]
          and build_dir.name == f"{meta['version']}-{region}", "Version row, index.json and directory name disagree")
    # Tavern reads no encrypted build: an empty KeyRing is a rule, not a number.
    check(not v["KeyRing"], "The build names a KeyRing (encrypted configs)")
    measured.update(region=region, version=v["VersionsName"], build_id=int(v["BuildId"]),
                    build_config=v["BuildConfig"], cdn_config=v["CDNConfig"],
                    cdn_hosts=cdn["Hosts"].split(), cdn_path=cdn["Path"], cdn_config_path=cdn["ConfigPath"])
    host, path = cdn["Hosts"].split()[0], cdn["Path"]
    check(host == meta["cdn_host"] and path == meta["cdn_path"], "CDN selection")

    def verify_url(url, kind, key, suffix=""):
        check(re.fullmatch("[0-9a-f]{32}", key), f"Invalid key {key}")
        check(url.endswith(f"/{path}/{kind}/{key[:2]}/{key[2:4]}/{key}{suffix}"), f"CDN URL mismatch: {url}")

    for role, column in (("build config", "BuildConfig"), ("CDN config", "CDNConfig")):
        verify_url(urls[role], "config", v[column])
        check(md5(files[role]).hex() == v[column], f"Wrong raw config MD5: {role}")
    build = config(files["build config"])
    cdn_config = config(files["CDN config"])
    for field, role in (("encoding", "encoding table"), ("install", "install manifest")):
        verify_url(urls[role], "data", build[field][1])
    archives = cdn_config["archives"]
    sizes = list(map(int, cdn_config["archives-index-size"]))
    verify_url(urls["archive index"], "data", archives[0], ".index")
    check(len(archives) == len(sizes), "Archive list and sizes differ in length")
    check(len(cdn_config["patch-archives"]) == len(cdn_config["patch-archives-index-size"]), "Patch archive list")
    measured.update(build_config_fields=len(build), cdn_config_fields=len(cdn_config), archives=len(archives),
                    first_archive_index_listed=sizes[0], last_archive=archives[-1],
                    patch_archives=len(cdn_config["patch-archives"]),
                    archive_group=cdn_config.get("archive-group", []), file_index=cdn_config.get("file-index", []),
                    file_index_size=cdn_config.get("file-index-size", []), build_uid=build.get("build-uid", []),
                    first_archive_index_bytes=len(files["archive index"]))
    print(f"BPSV versions={len(versions)} cdns={len(cdns)} {region} build={v['BuildId']} host={host}/{path}")
    print(f"Configs raw MD5 OK: {v['BuildConfig']} {v['CDNConfig']}")
    print(f"Archives={len(archives)} patch archives={measured['patch_archives']} first index: "
          f"listed={sizes[0]} actual={len(files['archive index'])}")
    return files, records, build, archives


def decode_blte(blob, keys, sizes, modes=None):
    """Decodes a BLTE object with a chunk table and N or Z chunks; checks the
    keys and sizes, and the chunk modes when `modes` is given."""
    return decode_blte_modes(blob, keys, sizes, modes)[0]


def decode_blte_modes(blob, keys, sizes, modes=None):
    content_key, encoding_key = map(bytes.fromhex, keys)
    decoded_size, encoded_size = map(int, sizes)
    r = Reader(blob)
    check(r.take(4) == b"BLTE" and len(blob) == encoded_size, "BLTE magic or size")
    header = r.integer(4)
    check(r.integer(1) == 15, "Expected BLTE table format 0x0f")
    count = r.integer(3)
    check(count and header == 12 + 24 * count and md5(blob[:header]) == encoding_key,
          "BLTE header length or EKey")
    entries = [struct.unpack(">II16s", r.take(24)) for _ in range(count)]
    output = bytearray()
    actual_modes = bytearray()
    for packed, unpacked, checksum in entries:
        block = r.take(packed)
        check(block and md5(block) == checksum, "BLTE chunk size or checksum")
        mode = block[:1]
        actual_modes.extend(mode)
        if mode == b"N":
            data = block[1:]
        elif mode == b"Z":
            stream = zlib.decompressobj()
            data = stream.decompress(block[1:], unpacked + 1)
            check(stream.eof and not stream.unused_data and not stream.unconsumed_tail,
                  "Incomplete or oversized zlib stream")
        else:
            raise ValueError(f"Unknown BLTE mode {mode!r}")
        check(len(data) == unpacked, "Decoded chunk length")
        output.extend(data)
    check((modes is None or actual_modes == modes) and not r.remaining, "BLTE modes or trailing data")
    check(len(output) == decoded_size and md5(output) == content_key, "Content size or CKey")
    print(f"BLTE header={header} chunks={count} modes={actual_modes.decode()} bytes={encoded_size}->{decoded_size}")
    return bytes(output), actual_modes.decode()


def pages(r, count, key_size, page_size):
    index = [(r.take(key_size), r.take(16)) for _ in range(count)]
    for first, checksum in index:
        data = r.take(page_size)
        check(md5(data) == checksum, f"Page checksum for {first.hex()}")
        yield first, Reader(data)


def add_key(records, key, value, previous, first, start):
    check((not start or key == first) and key > previous, f"Key ordering/index at {key.hex()}")
    records[key] = value


def encoding_table(data, measured):
    r = Reader(data)
    check(r.take(2) == b"EN", "EN magic")
    header = struct.unpack(">BBBHHIIBI", r.take(20))
    version, ck, ek, c_kib, e_kib, nc, ne, _, spec_size = header
    check((version, ck, ek) == (1, 16, 16), "EN version and key sizes")
    specs = Reader(r.take(spec_size))
    strings = []
    while specs.remaining:
        strings.append(specs.string())
    content, encoded = {}, {}
    previous = b""
    for first, page in pages(r, nc, ck, 1024 * c_kib):
        while page.remaining:
            start = page.pos == 0
            count = page.integer(1)
            if count == 0:
                check(not start and not any(page.take(page.remaining)), "CKey padding")
                break
            size, key = page.integer(5), page.take(ck)
            alternatives = tuple(page.take(ek) for _ in range(count))
            add_key(content, key, (size, alternatives), previous, first, start)
            previous = key
    previous = b""
    for first, page in pages(r, ne, ek, 1024 * e_kib):
        while page.remaining >= ek + 9:
            start = page.pos == 0
            key, spec, size = page.take(ek), page.integer(4), page.integer(5)
            if not any(key) and spec in (0, 0xffffffff):
                check(not start and size == 0, "EKey padding record")
                break
            check(spec < len(strings), "ESpec ordinal out of range")
            add_key(encoded, key, size, previous, first, start)
            previous = key
        check(not any(page.take(page.remaining)), "EKey page trailing bytes")
    file_espec = r.take(r.remaining).decode()
    check(all(keys[0] in encoded for _, keys in content.values()), "EN cross-reference")
    measured["encoding"] = {
        "content_page_kib": c_kib, "encoded_page_kib": e_kib, "content_pages": nc, "encoded_pages": ne,
        "espec_block_bytes": spec_size, "especs": len(strings), "file_espec": file_espec,
        "content_keys": len(content), "encoded_keys": len(encoded),
        "most_encoding_keys_per_content": max(len(keys) for _, keys in content.values()),
        "content_key_min": min(content).hex(), "content_key_max": max(content).hex(),
        "encoded_key_min": min(encoded).hex(), "encoded_key_max": max(encoded).hex(),
    }
    print(f"EN pages={nc}+{ne} MD5 OK; CKeys={len(content)} EKeys={len(encoded)} ESpecs={len(strings)}")
    return content, encoded


def install_manifest(data, content, measured):
    r = Reader(data)
    check(r.take(2) == b"IN", "IN magic")
    version, ck, tag_count, count = struct.unpack(">BBHI", r.take(8))
    check((version, ck) == (1, 16), "IN version and key size")
    mask_size = (count + 7) // 8
    tags = {}
    for _ in range(tag_count):
        name, group = r.string(), r.integer(2)
        check(name not in tags, f"Duplicate tag {name}")
        tags[name] = (group, r.take(mask_size))
    entries_at = r.pos
    a, b, c = (tags[name][1] for name in SELECTION)
    mask = bytes(x & y & z for x, y, z in zip(a, b, c, strict=True))
    names, keys = set(), set()
    matched = total = 0
    for i in range(count):
        name, key, size = r.string(), r.take(ck), r.integer(4)
        check(key in content and content[key][0] == size, f"IN -> EN mismatch for {name}")
        if mask[i // 8] & (0x80 >> (i % 8)):
            matched += 1
            names.add(name)
            keys.add(key)
            total += size
    check(not r.remaining, "IN trailing bytes")
    check(matched == len(names), "A selected path appears twice")
    measured["install"] = {
        "tags": tag_count, "entries": count, "entries_start": entries_at,
        "selection_tags": SELECTION, "selection_tag_groups": [tags[k][0] for k in SELECTION],
        "selection_mask_bits": sum(x.bit_count() for x in mask), "selected_files": matched,
        "selected_unique_content_keys": len(keys), "selected_bytes": total,
    }
    print(f"IN tags={tag_count} entries={count} selected={matched} unique CKeys={len(keys)} bytes={total}")


def archive_index(data, archive_key, encoded=None, offsets=True):
    """Checks one archive index (or, without offsets, the loose-object
    index the CDN config names as file-index); returns its numbers."""
    footer = data[-28:]
    check(len(footer) == 28 and md5(footer).hex() == archive_key, "Index filename hash")
    check(footer[8:16] == bytes([1, 0, 0, 4, 4 if offsets else 0, 4, 16, 8]), "Index footer profile")
    count = int.from_bytes(footer[16:20], "little")
    check(md5(footer[8:20] + bytes(8))[:8] == footer[20:], "Index footer")
    kib, off, size, key_size, h = footer[11:16]
    block_size = kib * 1024
    block_count, extra = divmod(len(data) - len(footer), block_size + key_size + h)
    check(block_count and not extra, "Index TOC boundary")
    toc = data[block_count * block_size:-28]
    check(md5(toc)[:h] == footer[:h], "Index TOC checksum")
    tr = Reader(toc)
    ends = [tr.take(key_size) for _ in range(block_count)]
    records = {}
    previous = b""
    for i, end in enumerate(ends):
        block = data[i*block_size:(i+1)*block_size]
        check(md5(block)[:h] == tr.take(h), f"Index block {i} checksum")
        r = Reader(block)
        used = 0
        while r.remaining >= key_size + size + off:
            key = r.take(key_size)
            if not any(key):
                break
            length, offset = r.integer(size), r.integer(off) if off else 0
            check(key > previous and length > 0, "Index entry ordering or size")
            records[key] = (length, offset)
            previous = key
            used += 1
        check(used and previous == end and not any(r.take(r.remaining)), "Index block end or padding")
    check(len(records) == count and not tr.remaining, "Index element count")
    low, high = min(records), max(records)
    kind = "INDEX" if offsets else "loose-object index"
    print(f"{kind} blocks={block_count} entries={count} TOC={footer[:h].hex()} footer={footer[20:].hex()} ({archive_key})")
    return {"bytes": len(data), "blocks": block_count, "entries": count, "toc_checksum": footer[:8].hex(),
            "footer_checksum": footer[20:].hex(),
            "first": [low.hex(), *records[low]], "last": [high.hex(), *records[high]],
            **({"keys_in_encoding_table": len(records.keys() & encoded.keys())} if encoded is not None else {})}


def measure(build_dir):
    """Every number of a build, after checking every format rule."""
    measured = {"build": build_dir.name}
    files, records, build, archives = read_capture(build_dir, measured)
    raw_en, measured["encoding_blte_modes"] = decode_blte_modes(
        files["encoding table"], build["encoding"], build["encoding-size"])
    raw_in, measured["install_blte_modes"] = decode_blte_modes(
        files["install manifest"], build["install"], build["install-size"])
    measured["encoding_bytes"], measured["install_bytes"] = len(raw_en), len(raw_in)
    content, encoded = encoding_table(raw_en, measured)
    key, blob_key = map(bytes.fromhex, build["install"])
    check(content[key] == (len(raw_in), (blob_key,)) and encoded[blob_key] == len(files["install manifest"]),
          "Install manifest lookup through EN")
    install_manifest(raw_in, content, measured)
    indexes = {}
    for role in ("archive index", "selected archive index"):
        for record, blob in records.get(role, []):
            name = record["file"]
            if name not in indexes:
                indexes[name] = archive_index(blob, name[:32], encoded if role == "archive index" else None)
    measured["archive_indexes"] = indexes
    for record, blob in records.get("loose object index", []):
        check(record["file"][:32] in measured["file_index"], "The recorded loose-object index is not the CDN config's")
        measured["loose_object_index"] = archive_index(blob, record["file"][:32], offsets=False)
    objects = {}
    for role in ("selected archive range", "selected loose object"):
        for record, blob in records.get(role, []):
            ckey, ekey = record["content_key"], record["encoding_key"]
            check(ekey in {k.hex() for k in content[bytes.fromhex(ckey)][1]}, f"{record['file']}: EKey not the CKey's")
            decoded, modes = decode_blte_modes(blob, (ckey, ekey), (record["content_size"], len(blob)))
            objects[record["file"]] = {"for_path": record["for_path"], "decoded_bytes": len(decoded),
                                       "decoded_md5": hashlib.md5(decoded).hexdigest(), "blte_modes": modes,
                                       "espec": record.get("espec", "")}
    measured["objects"] = objects
    return measured


def differences(expected, measured, at=""):
    found = []
    for key in sorted(set(expected) | set(measured)):
        where = f"{at}.{key}" if at else key
        if key not in measured:
            found.append(f"{where}: expected {expected[key]!r}, not measured")
        elif key not in expected:
            found.append(f"{where}: measured {measured[key]!r}, not in {EXPECTED}")
        elif isinstance(expected[key], dict) and isinstance(measured[key], dict):
            found += differences(expected[key], measured[key], where)
        elif expected[key] != measured[key]:
            found.append(f"{where}: expected {expected[key]!r}, measured {measured[key]!r}")
    return found


def recorded_builds():
    return sorted(path for path in RECORDED.iterdir() if (path / "index.json").exists())


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog=__doc__[__doc__.index("\n"):])
    parser.add_argument("builds", nargs="*", type=Path)
    parser.add_argument("--all", action="store_true", help=f"every build under {RECORDED}")
    parser.add_argument("--write-expected", action="store_true", help="measure and write BUILD_DIR/expected.json")
    args = parser.parse_args()
    builds = recorded_builds() if args.all else (args.builds or [FIXTURE])
    failed = 0
    for build_dir in builds:
        build_dir = build_dir.resolve()
        print(f"== {build_dir.name}")
        try:
            measured = measure(build_dir)
        except (OSError, ValueError, KeyError, struct.error, zlib.error) as error:
            print(f"Verification failed: {build_dir.name}: {error}")
            failed += 1
            continue
        target = build_dir / EXPECTED
        if args.write_expected:
            measured = {"generated_by": "tools/verify_fixture_formats.py", **measured}
            target.write_text(json.dumps(measured, indent=2, sort_keys=True) + "\n")
            print(f"wrote {target}")
            continue
        if not target.exists():
            print(f"Verification failed: {build_dir.name}: no {EXPECTED}; write it with --write-expected and review it")
            failed += 1
            continue
        expected = json.loads(target.read_text())
        expected.pop("generated_by", None)
        found = differences(expected, measured)
        if found:
            print(f"Verification failed: {build_dir.name} differs from its {EXPECTED}:")
            for line in found:
                print(f"  {line}")
            failed += 1
        else:
            print(f"{build_dir.name}: every format rule holds; the numbers equal {EXPECTED}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
