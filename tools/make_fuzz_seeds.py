#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write small, valid seed inputs for the fuzz harnesses.

    tools/make_fuzz_seeds.py HARNESS OUT_DIR [--build DIR ...]

HARNESS is one of the harnesses of tests/fuzz and tests/unity/fuzz; bin/fuzz
calls this for each before it runs it. Every seed is a real input of the
format or is cut from one (the source is named next to each maker below); a
few formats get hand-written seeds in the documented format.

Each --build DIR is a build in the layout bin/record-fixtures writes: the
synthetic builds bin/fuzz writes into its own directory with
tests/synthetictool (the same bytes on every machine), and every recording
of Blizzard's servers that is present (build/recordings, not part of the
repository). The patch-service, BLTE, encoding-table, install-manifest,
archive-index, Content-Range and install-state seeds come from them, so a
fresh checkout fuzzes the parsers from the same starting points as a
machine with a recording, only from smaller builds. Other sources outside
git (reference/, build/) are used when they are there and skipped
otherwise, so those harnesses may start from fewer seeds on another
machine; their corpus in build/fuzz-corpus keeps what earlier runs found
either way.

A recorded encoding table and install manifest are 3 and 4 MB after BLTE
decoding, more than libFuzzer mutates well (it caps inputs at 1 MB), so the
seeds are cut from each build's: whole pages of the encoding table with
their page index entries, and a few entries of the install manifest with
every tag and the masks recomputed for those entries. The cuts keep the
format's rules: pages stay in their order, so keys still rise, and every
mask is rebuilt at the new length. The archive index seeds are each build's
indexes as they are (its loose-object index too, when the build has one),
plus loose-object indexes written by fake_patch_service.loose_object_index
from the keys and sizes of an archive index, in 1 KiB and 4 KiB blocks, and,
when Blizzard's own was fetched into build/loose-index/ (the CDN config's
file-index key, fetched from data/ as src/engine/cdnurl.h builds the URL),
its first blocks' entries written out again as a small index of the same
layout. The BLTE decoding is the independent one in
verify_fixture_formats.py, not the engine's.
"""
import argparse
import json
import os
import re
import sys
from pathlib import Path

from fake_patch_service import loose_object_index
from verify_fixture_formats import config, decode_blte

# The builds given with --build.
BUILDS: list[Path] = []


def records(build):
    return json.loads((build / "index.json").read_text())["files"]


def file_of_role(build, role):
    return next(build / r["file"] for r in records(build) if r["role"] == role)


def decoded(build, field):
    settings = config(file_of_role(build, "build config").read_bytes())
    role = {"encoding": "encoding table", "install": "install manifest"}[field]
    return decode_blte(file_of_role(build, role).read_bytes(), settings[field], settings[f"{field}-size"])


def encoding_seeds():
    seeds = {}
    for build in BUILDS:
        data = decoded(build, "encoding")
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
        seeds[f"{build.name}-first-and-last-pages"] = table([0, c_count - 1], [0, e_count - 1])
        seeds[f"{build.name}-first-pages"] = table([0], [0])
        seeds[f"{build.name}-middle-pages"] = table([c_count // 2, c_count // 2 + 1], [e_count // 2])
        # A whole table, when it is small enough to mutate (a synthetic one).
        if len(data) <= 256 * 1024:
            seeds[f"{build.name}-whole"] = data
    return seeds


def manifest_seeds():
    seeds = {}
    for build in BUILDS:
        data = decoded(build, "install")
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

        seeds[f"{build.name}-first-entries"] = manifest(range(min(64, count)))
        seeds[f"{build.name}-spread-entries"] = manifest(range(0, count, max(1, count // 67)))
        seeds[f"{build.name}-last-entries"] = manifest(range(max(0, count - 30), count))
    return seeds


def index_seeds():
    seeds = {}
    first = None
    for build in BUILDS:
        for record in records(build):
            if record["file"].endswith(".index"):
                seeds[f"{build.name}-{record['file']}"] = (build / record["file"]).read_bytes()
                if record["role"] == "archive index" and first is None:
                    first = seeds[f"{build.name}-{record['file']}"]
    # Loose-object indexes: the entries (key, size) of an archive index
    # without their offsets.
    entries = []
    blocks = (len(first) - 28) // (4096 + 24)
    for block in range(0, blocks * 4096, 4096):
        for at in range(block, block + 4096 - 23, 24):
            key = first[at:at + 16]
            if key == bytes(16):
                break
            entries.append((key, int.from_bytes(first[at + 16:at + 20], "big")))
    seeds["loose-1k.index"] = loose_object_index(entries[:120], block_kib=1)[0]
    seeds["loose-4k.index"] = loose_object_index(entries[:205], block_kib=4)[0]
    for fetched in sorted((ROOT / "build" / "loose-index").glob("*.index"))[:1]:
        data = fetched.read_bytes()
        block_size = data[-28 + 11] * 1024
        if data[-28 + 12] != 0 or not block_size:
            continue
        cut = []
        for block in range(0, min(2 * block_size, len(data) - 28), block_size):
            for at in range(block, block + block_size - 19, 20):
                if data[at:at + 16] == bytes(16):
                    break
                cut.append((data[at:at + 16], int.from_bytes(data[at + 16:at + 20], "big")))
        seeds["loose-fetched.index"] = loose_object_index(cut, block_kib=4)[0]
    return seeds


ROOT = Path(__file__).resolve().parent.parent
REFERENCE = ROOT / "reference" / "game"
DATA = REFERENCE / "Bin" / "Hearthstone_Data"
UNITY_DATA = ROOT / "tests" / "unity" / "data"
EVIDENCE = ROOT / "build" / "launch-evidence"


def read_if(path):
    return path.read_bytes() if path.is_file() else None


def text_seeds():
    """The patch-service tables and configs of every build."""
    seeds = {}
    for build in BUILDS:
        for path in build.iterdir():
            if path.name in ("versions", "cdns") or path.suffix in (".buildconfig", ".cdnconfig"):
                seeds[f"{build.name}-{path.name}"] = path.read_bytes()
    return seeds


def blte_seeds():
    """The BLTE objects of every build: the encoding table, the install
    manifest, and the recorded archive members and loose object (stored and
    zlib chunks, one to a dozen of them)."""
    return {f"{build.name}-{path.name}": path.read_bytes()
            for build in BUILDS for path in sorted(build.iterdir())
            if path.suffix in (".encoding", ".install", ".range", ".loose")}


def content_range_seeds():
    """The Content-Range values recorded with the ranges (index.json), and edge cases."""
    seeds = {}
    for build in BUILDS:
        for record in records(build):
            if "content_range" in record:
                seeds[f"{build.name}-{record['file']}"] = record["content_range"].encode()
    for name, text in {"star": "bytes 0-0/*", "upper": "BYTES 5-9/10", "length": "28868",
                       "max": "bytes 0-9223372036854775806/9223372036854775807"}.items():
        seeds[name] = text.encode()
    return seeds


def known_callback_fields():
    """The closed list of field names src/login/callbackshape.cpp keeps (knownField).

    These are the names a real login's callback returned; the shape record
    the program writes after a login (login-callback-shape.json in its state
    directory) holds only a subset of them in order, never values. The seeds
    take the list from the source so they need nothing outside the repository."""
    source = (ROOT / "src" / "login" / "callbackshape.cpp").read_text()
    match = re.search(r"for \(const char \*known : \{([^}]*)\}\)", source)
    if not match:
        raise SystemExit("make_fuzz_seeds: the field list of src/login/callbackshape.cpp was not found")
    return re.findall(r'"([^"]+)"', match.group(1))


def callback_seeds():
    """Callback addresses with every field name a real login returned (fictional values)."""
    values = {"ST": "EU-FICTIONAL%2BONLY", "STT": "EU-ABCDEF0123", "accountId": "17",
              "flowTrackingId": "0f1e2d3c-made-up", "flow_type": "hard_account_login"}
    query = "&".join(f"{name}={values.get(name, 'x')}" for name in known_callback_fields())
    return {
        "known-fields": f"blizzard-hearthstone://localhost:0/?{query}".encode(),
        "card-example": b"blizzard-hearthstone://localhost:0/?accountId=17&ST=EU-FICTIONAL%2BONLY&flow_type=hard_account_login",
        "no-prefix": b"blizzard-hearthstone://localhost/?ST=FICTIONAL",
        "stt": b"blizzard-hearthstone://localhost:0/?STT=EU-ABCDEF0123",
        "login-page": b"https://eu.account.battle.net/login/en/?ref=blizzard-hearthstone://localhost:0/&app=wtcg",
        "linking": b"https://account.battle.net/creation/flow/linking?ST=EU-x",
    }


def launch_settings_seeds():
    """Prefixes and variables from the README and the settings tests; byte 0 splits."""
    def seed(prefix, environment):
        body = prefix + environment
        split = 0 if not body else round(255 * len(prefix) / len(body))
        return bytes([split]) + body
    return {
        "gamescope": seed(b"gamescope -f --", b"MANGOHUD=1\n"),
        "quoted": seed(b"env 'A B'=1 mangohud", b"# a note\nDXVK_HUD=fps\n  LANG = C.UTF-8\n"),
        "escaped": seed(b"echo \\\" done", b"A=1\nB=\n"),
        "reserved": seed(b"", b"HOME=/tmp\n"),
    }


def settings_seeds():
    """Settings files in the documented format (src/app/settingsfile.h)."""
    full = {
        "format": 1, "region": "us", "gameLocale": "deDE", "updateBeforePlaying": False, "graphicsQuality": "high",
        "frameRateLimit": 60, "vsync": False, "commandPrefix": "gamescope -f --", "environment": "MANGOHUD=1\n# off\n",
        "closeOnLaunch": True, "illustration": "fireside", "firelight": False, "screenMode": "window",
        "windowSize": "", "game": {"soundVolume": 40, "streamerMode": 1, "unknownOption": 3}, "loginPageStyle": False,
        "locations": {"gameDirectory": "/home/user/games/hs", "store": "/home/user/.cache/tavern/store",
                      "gameHome": "/home/user/.local/share/tavern/game-home", "standIns": "/usr/lib/tavern/stubs"},
        "addedByANewerTavern": [1, 2, 3],
    }
    return {
        "full": json.dumps(full, indent=4).encode(),
        "empty-object": b"{}",
        "defaults": json.dumps({"format": 1, "region": "eu", "gameLocale": "enUS"}).encode(),
    }


def install_state_seeds():
    """install.json in its documented format with the paths, sizes and MD5s of
    each build's install manifest (the selected files; paths as the manifest
    names them), and those of the reference install when its file list is
    there (bin/reference-manifest writes it beside the recordings)."""
    origins = ["blizzard", "unity-player", "mono-config", "stand-in", "player-icon", "stand-in-record"]
    sources = []
    for build in BUILDS:
        data = decoded(build, "install")
        tag_count, count = int.from_bytes(data[4:6], "big"), int.from_bytes(data[6:10], "big")
        mask_size, at, masks = (count + 7) // 8, 10, {}
        for _ in range(tag_count):
            end = data.index(b"\0", at)
            masks[data[at:end].decode()] = data[end + 3:end + 3 + mask_size]
            at = end + 3 + mask_size
        rows = []
        for i in range(count):
            end = data.index(b"\0", at)
            path, key, size = data[at:end].decode(), data[end + 1:end + 17], int.from_bytes(data[end + 17:end + 21], "big")
            at = end + 21
            if all(masks[tag][i // 8] & (0x80 >> (i % 8)) for tag in ("OSX", "enUS", "Production")):
                rows.append((path, size, key.hex()))
        meta = json.loads((build / "index.json").read_text())
        sources.append((build.name, rows, meta))
    reference = Path(os.environ.get("TAVERN_RECORDINGS", ROOT / "build" / "recordings")) / "reference-manifest.tsv"
    if reference.is_file() and sources:
        rows = []
        for line in reference.read_text().splitlines():
            cells = line.split("\t")
            if len(cells) == 3 and len(cells[0]) == 32:
                rows.append((cells[2], int(cells[1]), cells[0]))
        sources.append(("reference", rows, sources[0][2]))

    def state(picked, meta):
        configs = {r["role"]: r["file"].split(".")[0] for r in meta["files"] if r["role"] in ("build config", "CDN config")}
        return json.dumps({
            "format": 1, "generation": 3, "transaction": "9f3c1a", "product": "hsb", "region": meta["region"],
            "locale": "enUS", "version": meta["version"], "buildId": int(meta["build_id"]),
            "buildConfig": configs["build config"], "cdnConfig": configs["CDN config"], "only": [],
            "unityVersion": "6000.3.11f1",
            "files": [[path, size, md5, str(1764420000123456789 + i), 0o644, origins[i % len(origins)]]
                      for i, (path, size, md5) in enumerate(picked)],
        }, separators=(",", ":")).encode()

    seeds = {}
    for name, rows, meta in sources:
        seeds[f"{name}-first-files"] = state(rows[:40], meta)
        seeds[f"{name}-spread-files"] = state(rows[::max(1, len(rows) // 25)], meta)
    if sources:
        seeds["no-files"] = state([], sources[0][2])
    return seeds


def state_file_seeds():
    """The records of a real install (build/launch-evidence/game), the manifest
    of a real stand-in build (build/stubs) and lock records in installlock.cpp's
    format."""
    seeds = {}
    for name in (".tavern-stand-ins.json", ".tavern-unity-player.json"):
        blob = read_if(EVIDENCE / "game" / name)
        if blob:
            seeds[name.strip(".")] = blob
    blob = read_if(ROOT / "build" / "stubs" / "manifest.json")
    if blob:
        seeds["stubs-manifest.json"] = blob
    seeds["lock-play"] = json.dumps({"pid": 4242, "purpose": "play", "command": "tavern launch",
                                     "since": "2026-11-29T19:47:48Z", "gamePid": 4243,
                                     "gameStart": "123456"}).encode()
    seeds["lock-install"] = json.dumps({"pid": 4242, "purpose": "install", "command": "tavern install",
                                        "since": "2026-11-29T19:47:48Z"}).encode()
    return seeds


def game_file_seeds():
    """client.config of the reference install and the options.txt the game
    wrote in a real run; byte 0 tells the harness where the file starts."""
    seeds = {}
    for name, path in (("client.config", REFERENCE / "client.config"),
                       ("options.txt", EVIDENCE / "home" / "Library" / "Preferences" / "Blizzard" / "Hearthstone" / "options.txt")):
        blob = read_if(path)
        if blob:
            seeds[name] = b"\x00" + blob
            seeds[name + "-user-lines"] = b"\x00" + blob + b"Aurora.Port=1119\r\n aurora.env = custom\n\nno equals sign\n"
    return seeds


def mono_config_seeds():
    """Mono's config from the Unity package, and the installed one with the block."""
    seeds = {}
    for name, path in (("package", ROOT / "reference" / "unity-player" / "6000.3.11f1" / "Data" / "MonoBleedingEdge" / "etc" / "mono" / "config"),
                       ("installed", EVIDENCE / "game" / "Bin" / "Hearthstone_Data" / "MonoBleedingEdge" / "etc" / "mono" / "config")):
        blob = read_if(path)
        if blob:
            seeds[name] = blob
    return seeds


def unity_version_seeds():
    """The first 4 KiB of the serialized files of the reference install, after
    their real size as 8 little-endian bytes."""
    seeds = {}
    for name in ("globalgamemanagers", "globalgamemanagers.assets", "resources.assets", "level0"):
        path = DATA / name
        if path.is_file():
            with path.open("rb") as file:
                seeds[name] = path.stat().st_size.to_bytes(8, "little") + file.read(4096)
    return seeds


def release_api_seeds():
    """The recorded release API answer, whole and cut to one release."""
    raw = (UNITY_DATA / "api-6000.3.11f1.json").read_bytes()
    answer = json.loads(raw)
    one = dict(answer, results=answer["results"][:1])
    return {"recorded": raw, "one-release": json.dumps(one).encode()}


def release_check_seeds():
    """Answers of the latest Tavern release shaped like GitHub's documented
    example, hostile ones, and the check's record (src/releasecheck)."""
    page = "https://github.com/VkareGit/tavern/releases/tag/"
    answer = {"url": "https://api.github.com/repos/VkareGit/tavern/releases/1", "id": 1, "tag_name": "v0.10.0",
              "html_url": page + "v0.10.0", "name": "Tavern 0.10.0", "draft": False, "prerelease": False,
              "body": "What changed.", "assets": []}
    record = {"format": 1, "lastAttempt": "2026-11-30T12:00:00Z", "failures": 2, "latest": "0.10.0", "dismissed": "0.9.0"}
    return {
        "answer": json.dumps(answer).encode(),
        "pre-release": json.dumps(dict(answer, tag_name="v0.11.0-rc.1", prerelease=True)).encode(),
        "other-page": json.dumps(dict(answer, html_url="https://elsewhere.example/VkareGit/tavern/releases/tag/v0.10.0")).encode(),
        "climbing-page": json.dumps(dict(answer, html_url=page + "v0.10.0/../../../x")).encode(),
        "record": json.dumps(record).encode(),
        "version": b"0.10.0",
    }


def gzip_seeds():
    """The recorded head of the player package's cpio payload, gzipped; byte 0
    is the harness's piece size."""
    import gzip
    import io
    import zlib
    content = (UNITY_DATA / "cpio-head.cpio").read_bytes()[:3072]
    plain = gzip.compress(content, compresslevel=9, mtime=0)
    named = io.BytesIO()
    with gzip.GzipFile(filename="Payload", mode="wb", fileobj=named, mtime=0) as file:
        file.write(content[:1024])
    # Every optional header field: FEXTRA, FNAME, FCOMMENT and FHCRC.
    header = b"\x1f\x8b\x08\x1e" + bytes(4) + b"\x02\x03" + b"\x04\x00ab\x00\x00" + b"name\x00" + b"comment\x00"
    header += (zlib.crc32(header) & 0xffff).to_bytes(2, "little")
    body = zlib.compressobj(9, zlib.DEFLATED, -15)
    deflated = body.compress(content[:512]) + body.flush()
    full = header + deflated + zlib.crc32(content[:512]).to_bytes(4, "little") + (512).to_bytes(4, "little")
    return {"payload-head": b"\x00" + plain, "named": b"\x07" + named.getvalue(), "every-field": b"\x01" + full}


def managed_seeds():
    """The smallest DLLs of the reference install that import native functions."""
    managed = DATA / "Managed"
    names = ["Assembly-CSharp-firstpass.dll", "Blizzard.T5.NativeApis.dll", "UniSDK.NgWebView.Runtime.dll",
             "AppsFlyer.dll", "Blizzard.T5.Tact3.Runtime.dll", "Blizzard.Commerce.Bindings.dll"]
    return {name: (managed / name).read_bytes() for name in names if (managed / name).is_file()}


def elf_seeds():
    """The stand-in libraries of a real build (build/stubs/lib), the small ones."""
    lib = ROOT / "build" / "stubs" / "lib"
    if not lib.is_dir():
        return {}
    return {path.name: path.read_bytes() for path in sorted(lib.glob("*.so")) if path.stat().st_size < 64 * 1024}


def icns_seeds():
    """PlayerIcon.icns of the reference install with only its small elements,
    and with ic08 (the one Tavern reads) among them."""
    blob = read_if(DATA / "Resources" / "PlayerIcon.icns")
    if not blob:
        return {}
    elements, at = [], 8
    while at + 8 <= len(blob):
        size = int.from_bytes(blob[at + 4:at + 8], "big")
        if size < 8:
            break
        elements.append(blob[at:at + size])
        at += size

    def icns(picked):
        body = b"".join(picked)
        return b"icns" + (8 + len(body)).to_bytes(4, "big") + body

    small = [e for e in elements if len(e) < 8192]
    ic08 = [e for e in elements if e[:4] == b"ic08"]
    return {"small-elements": icns(small), "with-ic08": icns(small[:2] + ic08)}


def write(out, seeds, label):
    out.mkdir(parents=True, exist_ok=True)
    for name, blob in seeds.items():
        (out / name).write_bytes(blob)
        print(f"{label}: {name} {len(blob)} bytes")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog=__doc__[__doc__.index("\n"):])
    parser.add_argument("harness")
    parser.add_argument("out", type=Path)
    parser.add_argument("--build", type=Path, action="append", default=[],
                        help="a build directory in record-fixtures' layout (synthetic or recorded); repeatable")
    args = parser.parse_args()
    BUILDS.extend(path.resolve() for path in args.build)
    makers = {
        "encodingtable": encoding_seeds, "installmanifest": manifest_seeds, "archiveindex": index_seeds,
        "blte": blte_seeds, "textparsers": text_seeds, "bytereader": dict,
        "contentrange": content_range_seeds, "callback": callback_seeds, "launchsettings": launch_settings_seeds,
        "settings": settings_seeds, "installstate": install_state_seeds, "statefiles": state_file_seeds,
        "gamefiles": game_file_seeds, "monoconfig": mono_config_seeds, "unityversion": unity_version_seeds,
        "releaseapi": release_api_seeds, "releasecheck": release_check_seeds, "gzip": gzip_seeds, "managedimports": managed_seeds,
        "elfexports": elf_seeds, "playericon": icns_seeds,
    }
    if args.harness not in makers:
        sys.exit(f"unknown harness {args.harness!r}; one of {', '.join(makers)}")
    needs_builds = {"encodingtable", "installmanifest", "archiveindex", "blte", "textparsers", "contentrange", "installstate"}
    if args.harness in needs_builds and not BUILDS:
        sys.exit(f"{args.harness}: no --build given (bin/fuzz writes the synthetic builds and passes them)")
    write(args.out, makers[args.harness](), args.harness)


if __name__ == "__main__":
    main()
