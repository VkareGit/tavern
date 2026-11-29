#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Serve a recorded build as if it were Blizzard's patch service and CDN.

    tools/fake_patch_service.py --fixture fixtures/ngdp/37.0.2.256589.255790-eu \\
        [--version 37.0.3.999999.255790 --build-id 999999] [--port 0] [--port-file FILE]

For trying bin/watch-game-version and bin/record-fixtures without the
network. It answers on 127.0.0.1:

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

and 404 for anything else. It prints the port it listens on (and writes it to
--port-file) and serves until it is stopped.
"""
import argparse
import http.server
import json
import re
import sys
from pathlib import Path


def make_handler(fixture: Path, version: str | None, build_id: str | None):
    records = {r["file"]: r for r in json.loads((fixture / "index.json").read_text())["files"]}

    def versions() -> bytes:
        lines = (fixture / "versions").read_text().splitlines()
        if not version:
            return (fixture / "versions").read_bytes()
        columns = [cell.split("!")[0] for cell in lines[0].split("|")]
        out = [lines[0]]
        for line in lines[1:]:
            if line.startswith("#") or not line.strip():
                out.append(line)
                continue
            cells = line.split("|")
            cells[columns.index("VersionsName")] = version
            cells[columns.index("BuildId")] = build_id or cells[columns.index("BuildId")]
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
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--port-file", type=Path)
    args = parser.parse_args()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port),
                                             make_handler(args.fixture.resolve(), args.version, args.build_id))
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
