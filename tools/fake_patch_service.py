#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Serve a recorded build as if it were Blizzard's patch service and CDN.

    tools/fake_patch_service.py --fixture build/recordings/37.0.2.256589.255790-eu \\
        [--version 37.0.3.999999.255790 --build-id 999999] [--file-index] \\
        [--port 0] [--port-file FILE]

For trying bin/watch-game-version and bin/record-fixtures without the
network. FIXTURE is a directory in the layout bin/record-fixtures writes: a
recording (build/recordings, not part of the repository) or a synthetic
build written by tavern-synthetic-build (tests/synthetictool), which is
there on every checkout. It answers on 127.0.0.1:

  /hsb/versions, /hsb/cdns     the build's recorded tables; with --version and
                               --build-id every row's VersionsName and BuildId
                               are replaced, so the same files look like a new
                               build to a client
  /<path>/config/xx/yy/<key>   the recorded build or CDN config <key>
  /<path>/data/xx/yy/<key>     the recorded encoding table, install manifest or
                               loose object <key>; with a Range header, the
                               recorded range of archive <key> it names, with
                               the Content-Range recorded beside it
  /<path>/data/xx/yy/<key>.index
                               a recorded archive index

and 404 for anything else. A recording holds no loose-object index (the
CDN config's file-index is 1.5 MB of Blizzard's bytes and is not recorded),
so a client asking for it gets 404; a synthetic build written with
--with-file-index holds its own, served under its name. With --file-index the service writes one
itself: a loose-object index listing the recorded loose objects at their
recorded lengths (the layout of src/engine/fileindex.h),
served under its own name, and a CDN config that names it instead of
Blizzard's, served under its MD5, with every versions row's CDNConfig
pointing at it. Everything else is the recording, unchanged.
 It prints the port it listens on (and writes it to
--port-file) and serves until it is stopped.
"""
import argparse
import hashlib
import http.server
import json
import re
import sys
from pathlib import Path


def loose_object_index(entries: list[tuple[bytes, int]], block_kib: int = 4) -> tuple[bytes, str]:
    """A loose-object index of (encoding key, encoded size) pairs and its name.

    The block index layout (https://wowdev.wiki/TACT#Archive_Indexes_(.index))
    with a zero-byte offset field, as in the CDN config's file-index: blocks
    of 20-byte entries (key, 4-byte big-endian size) sorted by key and padded
    with zeros, then the last key of every block, the first 8 bytes of every
    block's MD5, and the 28-byte footer; the name is the MD5 of the footer.
    """
    entries = sorted(entries)
    block_size = block_kib * 1024
    per_block = block_size // 20
    blocks, last_keys = [], []
    for start in range(0, len(entries), per_block):
        chunk = entries[start:start + per_block]
        block = b"".join(key + size.to_bytes(4, "big") for key, size in chunk)
        blocks.append(block + bytes(block_size - len(block)))
        last_keys.append(chunk[-1][0])
    toc = b"".join(last_keys) + b"".join(hashlib.md5(block).digest()[:8] for block in blocks)
    fields = bytes([1, 0, 0, block_kib, 0, 4, 16, 8]) + len(entries).to_bytes(4, "little")
    footer = hashlib.md5(toc).digest()[:8] + fields
    footer += hashlib.md5(fields + bytes(8)).digest()[:8]
    return b"".join(blocks) + toc + footer, hashlib.md5(footer).hexdigest()


def with_file_index(fixture: Path, records: dict) -> tuple[bytes, str, bytes, str, str]:
    """The recorded CDN config naming a loose-object index of the recorded
    loose objects instead of Blizzard's: (index, its name, config, its name,
    the recorded config's name)."""
    loose = [(bytes.fromhex(name[:32]), records[name]["size"]) for name in records if name.endswith(".loose")]
    index, index_name = loose_object_index(loose)
    recorded = next(name for name in records if name.endswith(".cdnconfig"))
    lines = []
    for line in (fixture / recorded).read_text().splitlines():
        if line.startswith("file-index ="):
            line = f"file-index = {index_name}"
        elif line.startswith("file-index-size ="):
            line = f"file-index-size = {len(index)}"
        lines.append(line)
    config = ("\n".join(lines) + "\n").encode()
    return index, index_name, config, hashlib.md5(config).hexdigest(), recorded[:32]


def make_handler(fixture: Path, version: str | None, build_id: str | None, file_index: bool = False):
    records = {r["file"]: r for r in json.loads((fixture / "index.json").read_text())["files"]}
    # Served bodies the recording does not hold, by (kind, key, suffix).
    made = {}
    config_names = {}
    if file_index:
        index, index_name, config, config_name, recorded_config = with_file_index(fixture, records)
        made[("data", index_name, ".index")] = index
        made[("config", config_name, None)] = config
        config_names[recorded_config] = config_name

    def versions() -> bytes:
        lines = (fixture / "versions").read_text().splitlines()
        if not version and not config_names:
            return (fixture / "versions").read_bytes()
        columns = [cell.split("!")[0] for cell in lines[0].split("|")]
        out = [lines[0]]
        for line in lines[1:]:
            if line.startswith("#") or not line.strip():
                out.append(line)
                continue
            cells = line.split("|")
            if version:
                cells[columns.index("VersionsName")] = version
                cells[columns.index("BuildId")] = build_id or cells[columns.index("BuildId")]
            config_column = columns.index("CDNConfig")
            cells[config_column] = config_names.get(cells[config_column], cells[config_column])
            out.append("|".join(cells))
        return ("\n".join(out) + "\n").encode()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            sys.stderr.write("fake_patch_service: " + format % args + "\n")

        def send(self, status, body=b"", headers=None):
            self.send_response(status)
            for name, value in (headers or {}).items():
                self.send_header(name, value)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path == "/hsb/versions":
                return self.send(200, versions())
            if self.path == "/hsb/cdns":
                return self.send(200, (fixture / "cdns").read_bytes())
            found = re.fullmatch(r"/[\w/.-]+/(config|data)/[0-9a-f]{2}/[0-9a-f]{2}/([0-9a-f]{32})(\.index)?", self.path)
            if not found:
                return self.send(404)
            kind, key, index = found.groups()
            if (kind, key, index) in made:
                return self.send(200, made[(kind, key, index)])
            if kind == "config":
                names = [f"{key}.buildconfig", f"{key}.cdnconfig"]
            elif index:
                names = [f"{key}.index"]
            elif self.headers.get("Range"):
                wanted = re.fullmatch(r"bytes=(\d+)-(\d+)", self.headers["Range"])
                if not wanted:
                    return self.send(416)
                name = f"{key}.{wanted.group(1)}-{wanted.group(2)}.range"
                if name not in records:
                    return self.send(416)
                return self.send(206, (fixture / name).read_bytes(),
                                 {"Content-Range": records[name].get("content_range", "")})
            else:
                names = [f"{key}.encoding", f"{key}.install", f"{key}.loose"]
            for name in names:
                if (fixture / name).is_file():
                    return self.send(200, (fixture / name).read_bytes())
            return self.send(404)

    return Handler


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog=__doc__[__doc__.index("\n"):])
    parser.add_argument("--fixture", type=Path, required=True)
    parser.add_argument("--version", help="the VersionsName every row of the versions table gets")
    parser.add_argument("--build-id", help="the BuildId every row gets")
    parser.add_argument("--file-index", action="store_true",
                        help="serve a loose-object index of the recorded loose objects and a CDN config naming it")
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--port-file", type=Path)
    args = parser.parse_args()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port),
                                             make_handler(args.fixture.resolve(), args.version, args.build_id, args.file_index))
    port = server.server_address[1]
    print(f"fake_patch_service: http://127.0.0.1:{port}/hsb serving {args.fixture}", flush=True)
    if args.port_file:
        args.port_file.write_text(f"{port}\n")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
