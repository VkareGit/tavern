#!/usr/bin/env python3
"""Write small, valid seed inputs for the binary-format fuzz harnesses.

    tools/make_fuzz_seeds.py encodingtable|installmanifest|archiveindex OUT_DIR

The recorded encoding table and install manifest are 3 and 4 MB after BLTE
decoding, more than libFuzzer mutates well (it caps inputs at 1 MB), so the
seeds are cut from them: whole pages of the encoding table with their real
page index entries, and a few entries of the install manifest with every tag
and the masks recomputed for those entries. The cuts keep the format's
rules: pages stay in their order, so keys still rise, and every mask is
rebuilt at the new length. The archive
index seeds are the recorded indexes as they are. bin/check runs this before
the fuzz stage; the BLTE decoding is the independent one in
verify_fixture_formats.py, not the engine's.
"""
import json
import sys
from pathlib import Path

from verify_fixture_formats import FIXTURE, config, decode_blte

BUILD_CONFIG = "db9bf1be15b694c65a3d16cf89c85b75.buildconfig"


def decoded(field, modes):
    build = config((FIXTURE / BUILD_CONFIG).read_bytes())
    suffix = {"encoding": ".encoding", "install": ".install"}[field]
    blob = (FIXTURE / (build[field][1] + suffix)).read_bytes()
    return decode_blte(blob, build[field], build[f"{field}-size"], modes)


def encoding_seeds():
    data = decoded("encoding", b"NZNNNNZ")
    c_page, e_page = 1024 * int.from_bytes(data[5:7], "big"), 1024 * int.from_bytes(data[7:9], "big")
    c_count, e_count = int.from_bytes(data[9:13], "big"), int.from_bytes(data[13:17], "big")
    spec_size = int.from_bytes(data[18:22], "big")
    especs = data[22:22 + spec_size]
    at = 22 + spec_size
    c_index = [data[at + 32 * i:at + 32 * (i + 1)] for i in range(c_count)]
    at += 32 * c_count
    c_pages = [data[at + c_page * i:at + c_page * (i + 1)] for i in range(c_count)]
    at += c_page * c_count
    e_index = [data[at + 32 * i:at + 32 * (i + 1)] for i in range(e_count)]
    at += 32 * e_count
    e_pages = [data[at + e_page * i:at + e_page * (i + 1)] for i in range(e_count)]
    tail = data[at + e_page * e_count:]

    def table(c_pick, e_pick):
        header = bytearray(data[:22])
        header[9:13] = len(c_pick).to_bytes(4, "big")
        header[13:17] = len(e_pick).to_bytes(4, "big")
        out = bytes(header) + especs
        out += b"".join(c_index[i] for i in c_pick) + b"".join(c_pages[i] for i in c_pick)
        out += b"".join(e_index[i] for i in e_pick) + b"".join(e_pages[i] for i in e_pick)
        return out + tail

    # Pages keep their order, so keys still rise; the last pages hold the
    # zero padding and the end record.
    return {
        "first-and-last-pages": table([0, c_count - 1], [0, e_count - 1]),
        "first-pages": table([0], [0]),
        "middle-pages": table([c_count // 2, c_count // 2 + 1], [e_count // 2]),
    }


def manifest_seeds():
    data = decoded("install", b"ZN")
    tag_count, count = int.from_bytes(data[4:6], "big"), int.from_bytes(data[6:10], "big")
    mask_size, at, tags = (count + 7) // 8, 10, []
    for _ in range(tag_count):
        end = data.index(b"\0", at)
        tags.append((data[at:end], data[end + 1:end + 3], data[end + 3:end + 3 + mask_size]))
        at = end + 3 + mask_size
    entries = []
    for _ in range(count):
        end = data.index(b"\0", at)
        entries.append(data[at:end + 21])
        at = end + 21
    assert at == len(data)

    def manifest(picked):
        size = (len(picked) + 7) // 8
        out = bytearray(data[:4]) + len(tags).to_bytes(2, "big") + len(picked).to_bytes(4, "big")
        for name, kind, mask in tags:
            new = bytearray(size)
            for j, i in enumerate(picked):
                if mask[i // 8] & (0x80 >> (i % 8)):
                    new[j // 8] |= 0x80 >> (j % 8)
            out += name + b"\0" + kind + new
        return bytes(out + b"".join(entries[i] for i in picked))

    return {
        "first-entries": manifest(range(64)),
        "spread-entries": manifest(range(0, count, 701)),
        "last-entries": manifest(range(count - 30, count)),
    }


def index_seeds():
    meta = json.loads((FIXTURE / "index.json").read_text())
    return {record["file"]: (FIXTURE / record["file"]).read_bytes()
            for record in meta["files"] if record["file"].endswith(".index")}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    makers = {"encodingtable": encoding_seeds, "installmanifest": manifest_seeds, "archiveindex": index_seeds}
    if sys.argv[1] not in makers:
        sys.exit(f"unknown harness {sys.argv[1]!r}; one of {', '.join(makers)}")
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    for name, blob in makers[sys.argv[1]]().items():
        (out / name).write_bytes(blob)
        print(f"{sys.argv[1]}: {name} {len(blob)} bytes")


if __name__ == "__main__":
    main()
