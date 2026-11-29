#!/usr/bin/env python3
"""Verify the recorded Hearthstone build offline. Run from any directory."""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import zlib

FIXTURE = (Path(__file__).resolve().parents[1] / "fixtures" / "ngdp"
           / "37.0.2.256589.255790-eu")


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


def read_capture():
    meta = json.loads((FIXTURE / "index.json").read_text())
    files = {}
    urls = {}
    for record in meta["files"]:
        blob = (FIXTURE / record["file"]).read_bytes()
        role = record["role"]
        check(len(blob) == record["size"] and md5(blob).hex() == record["md5"]
              and hashlib.sha256(blob).hexdigest() == record["sha256"], f"Capture changed: {role}")
        files[role] = blob
        urls[role] = record["url"]
    # The seven responses of the first recording, plus the objects of a few
    # selected files that bin/record-fixtures adds (any number of each).
    base = {"versions", "cdns", "build config", "CDN config", "encoding table", "install manifest", "archive index"}
    selected = {"selected archive index", "selected archive range", "selected loose object"}
    check(set(files) & base == base and set(files) <= base | selected, "Wrong capture inventory")
    for role in ("versions", "cdns"):
        check(urls[role] == f"http://us.patch.battle.net:1119/hsb/{role}", role)
    for role, length, seq in (("versions", 1795, 4151682), ("cdns", 1418, 3436418)):
        check(len(files[role]) == length and f"## seqn = {seq}".encode() in files[role].splitlines(),
              f"Recorded {role} metadata")
    versions = table(files["versions"], "Region")
    cdns = table(files["cdns"], "Name")
    check((len(versions), len(cdns)) == (12, 5), "BPSV row counts")
    region = meta["region"]
    v, cdn = versions[region], cdns[region]
    check(region == "eu" and meta["product"] == "hsb" and v["BuildId"] == meta["build_id"] == "256589"
          and v["VersionsName"] == meta["version"] == "37.0.2.256589.255790", "EU version")
    check(not v["KeyRing"] and cdn["Hosts"].split() == ["level3.blizzard.com", "eu.cdn.blizzard.com"]
          and cdn["ConfigPath"] == "tpr/configs/data", "EU host list and config path")
    host, path = cdn["Hosts"].split()[0], cdn["Path"]
    check(host == meta["cdn_host"] and path == meta["cdn_path"], "CDN selection")

    def verify_url(role, kind, key, suffix=""):
        check(re.fullmatch("[0-9a-f]{32}", key), f"Invalid key {key}")
        expected = f"http://{host}/{path}/{kind}/{key[:2]}/{key[2:4]}/{key}{suffix}"
        check(urls[role] == expected, f"CDN URL mismatch for {role}")

    for role, column in (("build config", "BuildConfig"), ("CDN config", "CDNConfig")):
        verify_url(role, "config", v[column])
        check(md5(files[role]).hex() == v[column], f"Wrong raw config MD5: {role}")
    build = config(files["build config"])
    cdn_config = config(files["CDN config"])
    for field, role in (("encoding", "encoding table"), ("install", "install manifest")):
        verify_url(role, "data", build[field][1])
    archives = cdn_config["archives"]
    sizes = list(map(int, cdn_config["archives-index-size"]))
    verify_url("archive index", "data", archives[0], ".index")
    check(len(archives) == len(sizes) == 97 and sizes[0] == 24748, "Archive list")
    check(len(cdn_config["patch-archives"]) == len(cdn_config["patch-archives-index-size"]) == 42,
          "Patch archive list")
    check(archives[-1] == "fdcd11807c425e08c0d2b560f078f00f"
          and cdn_config["archive-group"] == ["a6d985fb373187afb5c6cdff40f6a29c"]
          and cdn_config["file-index"] == ["9530fc99df2d8ee12b032562f62a9098"]
          and cdn_config["file-index-size"] == ["1549148"] and build["build-uid"] == ["hsb"],
          "Recorded build and CDN config fields")
    check(len(files["archive index"]) == 28868, "First index actual size")
    print(f"BPSV versions={len(versions)} cdns={len(cdns)} EU build={v['BuildId']} host={host}/{path}")
    print(f"Configs raw MD5 OK: {v['BuildConfig']} {v['CDNConfig']}")
    print("Archives=97 patch archives=42 first index: listed=24748 actual=28868")
    return files, build, archives[0]


def decode_blte(blob, keys, sizes, modes):
    content_key, encoding_key = map(bytes.fromhex, keys)
    decoded_size, encoded_size = map(int, sizes)
    r = Reader(blob)
    check(r.take(4) == b"BLTE" and len(blob) == encoded_size, "BLTE magic or size")
    header = r.integer(4)
    check(r.integer(1) == 15, "Expected recorded BLTE table format 0x0f")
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
    check(actual_modes == modes and not r.remaining, "BLTE modes or trailing data")
    check(len(output) == decoded_size and md5(output) == content_key, "Content size or CKey")
    print(f"BLTE header={header} chunks={count} modes={modes.decode()} bytes={encoded_size}->{decoded_size}")
    return bytes(output)


def pages(r, count, key_size, page_size):
    index = [(r.take(key_size), r.take(16)) for _ in range(count)]
    for first, checksum in index:
        data = r.take(page_size)
        check(md5(data) == checksum, f"Page checksum for {first.hex()}")
        yield first, Reader(data)


def add_key(records, key, value, previous, first, start):
    check((not start or key == first) and key > previous, f"Key ordering/index at {key.hex()}")
    records[key] = value


def encoding_table(data):
    r = Reader(data)
    check(r.take(2) == b"EN", "EN magic")
    header = struct.unpack(">BBBHHIIBI", r.take(20))
    check(header == (1, 16, 16, 4, 4, 433, 285, 0, 106), "EN header")
    _, ck, ek, c_kib, e_kib, nc, ne, _, spec_size = header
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
    check(r.take(r.remaining) == b"b:{22=n,106=z,13856=n,1773568=n,9120=n,1167360=n,*=z}", "File ESpec")
    check(len(content) == len(encoded) == 46320 and len(strings) == 6, "EN counts")
    check(all(len(keys) == 1 and keys[0] in encoded for _, keys in content.values()), "EN cross-reference")
    for label, table_, lo, hi in (
        ("CKey", content, "00003470fb6909d5859dbbb0208c6bf0", "fffe347c34767611112ef76ca4af2160"),
        ("EKey", encoded, "0001b9d35ec1cef623f60612e9bb1046", "fffe0eea3d93ed4bb7c2cf4d29bc3217"),
    ):
        check(min(table_).hex() == lo and max(table_).hex() == hi, f"{label} extremes")
    print(f"EN pages={nc}+{ne} MD5 OK; CKeys={len(content)} EKeys={len(encoded)} ESpecs={len(strings)}")
    return content, encoded


def install_manifest(data, content):
    r = Reader(data)
    check(r.take(2) == b"IN", "IN magic")
    version, ck, tag_count, count = struct.unpack(">BBHI", r.take(8))
    check((version, ck, tag_count, count) == (1, 16, 82, 47342), "IN header")
    mask_size = (count + 7) // 8
    tags = {}
    for _ in range(tag_count):
        name, group = r.string(), r.integer(2)
        check(name not in tags, f"Duplicate tag {name}")
        tags[name] = (group, r.take(mask_size))
    check(r.pos == 485996 and tags["astc"][0] == 4 and tags["EU"][0] == 2, "IN tags and entry start")
    wanted = ["OSX", "enUS", "Production"]
    check([tags[k][0] for k in wanted] == [1, 3, 8], "IN tag groups")
    a, b, c = (tags[name][1] for name in wanted)
    mask = bytes(x & y & z for x, y, z in zip(a, b, c, strict=True))
    check(sum(x.bit_count() for x in mask) == 5526, "Raw bit count including padding")
    names, keys = set(), set()
    matched = total = match_eu = 0
    for i in range(count):
        name, key, size = r.string(), r.take(ck), r.integer(4)
        check(key in content and content[key][0] == size, f"IN -> EN mismatch for {name}")
        bit = 0x80 >> (i % 8)
        if mask[i // 8] & bit:
            matched += 1
            match_eu += bool(tags["EU"][1][i // 8] & bit)
            names.add(name)
            keys.add(key)
            total += size
    check(not r.remaining and (matched, len(names), len(keys), total, match_eu)
          == (5524, 5524, 5497, 13287983093, 5485), "IN selection")
    print(f"IN tags={tag_count} entries={count} selected={matched} unique CKeys={len(keys)} bytes={total}")


def archive_index(data, archive_key, encoded):
    footer = data[-28:]
    check(len(footer) == 28 and md5(footer).hex() == archive_key, "Index filename hash")
    check(footer[8:16] == bytes([1, 0, 0, 4, 4, 4, 16, 8]), "Index footer profile")
    count = int.from_bytes(footer[16:20], "little")
    check(count == 1056 and md5(footer[8:20] + bytes(8))[:8] == footer[20:], "Index footer")
    kib, off, size, key_size, h = footer[11:16]
    block_size = kib * 1024
    block_count, extra = divmod(len(data) - len(footer), block_size + key_size + h)
    check(block_count == 7 and not extra, "Index TOC boundary")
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
            length, offset = r.integer(size), r.integer(off)
            check(key > previous and length > 0, "Index entry ordering or size")
            records[key] = (length, offset)
            previous = key
            used += 1
        check(used and previous == end and not any(r.take(r.remaining)), "Index block end or padding")
    check(len(records) == count and not tr.remaining, "Index element count")
    check(footer[:8].hex() == "137c8973f5d6528c" and footer[20:].hex() == "fac976710efe7907",
          "Recorded TOC and footer checksums")
    for key, expected in [(min(records), ("0034e0ff2f918568f7ca8fe32732939d", 55204, 165445187)),
                          (max(records), ("ffdaa09398f40a3ba253fe5a0d70ef85", 96900, 107146942))]:
        check((key.hex(), *records[key]) == expected, "Index extreme")
    check(not records.keys() & encoded.keys(), "Unexpected overlap with this build")
    print(f"INDEX blocks={block_count} entries={count} TOC={footer[:h].hex()} footer={footer[20:].hex()}")


def main():
    files, build, archive_key = read_capture()
    raw_en = decode_blte(files["encoding table"], build["encoding"], build["encoding-size"], b"NZNNNNZ")
    raw_in = decode_blte(files["install manifest"], build["install"], build["install-size"], b"ZN")
    content, encoded = encoding_table(raw_en)
    key, blob_key = map(bytes.fromhex, build["install"])
    check(content[key] == (len(raw_in), (blob_key,)) and encoded[blob_key] == len(files["install manifest"]),
          "Install manifest lookup through EN")
    install_manifest(raw_in, content)
    archive_index(files["archive index"], archive_key, encoded)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, struct.error, zlib.error) as error:
        sys.exit(f"Verification failed: {error}")
