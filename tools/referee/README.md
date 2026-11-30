<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TACT fixture comparison

Tavern and [cascette-py](https://github.com/wowemulation-dev/cascette-py/tree/dc0dfb89b146d80b363741de25c2be340c2da8fd)
read the same builds: the synthetic build of `tests/synthetic` (written for
each run by the build's `tests/synthetictool/tavern-synthetic-build`; the same
bytes on every machine), and the recording of Blizzard's build
`37.0.2.256589.255790-eu` when it is present (`build/recordings`, or
`$TAVERN_RECORDINGS`; recordings are not part of the repository). Without the
recording the run says `SKIP recorded: …` and compares the synthetic build
alone.
The referee is upstream `cascette-tools` 0.3.0 at commit
`dc0dfb89b146d80b363741de25c2be340c2da8fd`. Its five format modules handle
all binary and config parsing on the reference side. The small Python adapter
selects fields from their results. Only the live comparison imports this package.

## Run

From the project root, build the program and the static engine library once.

```sh
bin/build
tools/referee/run --offline
```

The offline run requires Python, a C++20 compiler, pkg-config, Qt 6 Core and zlib.
It checks each build's inventory against its `index.json` (SHA-256), runs
Tavern, and compares each result with the counts and digests cascette-py
produced: `synthetic.json` for the synthetic build, `recorded.json` for the
recording. It uses no network or third-party Python packages. Use
`--build DIR` for another completed build.

To run both parsers, install the pinned referee once in an empty directory.
The following was tested on x86-64 Linux with Python 3.14.8 and uv 0.13.10. The upstream
`uv.lock` pins transitive runtime dependencies. The virtual environments,
download caches and upstream Git checkout all stay under the chosen directory.

```sh
export TAVERN_REFEREE_DIR="$(mktemp -d /tmp/tavern-referee.XXXXXX)"
git init -q "$TAVERN_REFEREE_DIR/cascette"
git -C "$TAVERN_REFEREE_DIR/cascette" fetch -q --depth=1 \
    https://github.com/wowemulation-dev/cascette-py.git dc0dfb89b146d80b363741de25c2be340c2da8fd
git -C "$TAVERN_REFEREE_DIR/cascette" checkout -q --detach FETCH_HEAD
python3 -m venv "$TAVERN_REFEREE_DIR/bootstrap"
PIP_CACHE_DIR="$TAVERN_REFEREE_DIR/pip-cache" \
    "$TAVERN_REFEREE_DIR/bootstrap/bin/pip" install --no-index \
    'https://files.pythonhosted.org/packages/8b/99/fad906311e48fce22e4db71ee4c3df29bdb17b29eb36878f52b8dcd79237/uv-0.13.10-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl#sha256=7cc9c41b43d583e34c781fd3446405b06e9c5fa2db468ce2a534d353db6429e5'
UV_CACHE_DIR="$TAVERN_REFEREE_DIR/uv-cache" \
UV_PROJECT_ENVIRONMENT="$TAVERN_REFEREE_DIR/cascette-env" \
    "$TAVERN_REFEREE_DIR/bootstrap/bin/uv" sync --project "$TAVERN_REFEREE_DIR/cascette" \
    --python "$(command -v python3)" --no-managed-python --frozen --no-dev --no-install-project
tools/referee/run
```

Alternatively set `TAVERN_REFEREE_DIR="$PWD/build/referee-env"` before setup to use
the default lookup directory.

`synthetic.json` holds cascette-py's fingerprints of the synthetic build, so
it must be made again whenever the generator's output changes (tests/generator
fails with a pointer here when it does):

```sh
tools/referee/run --write-synthetic --build build
```

This runs the pinned cascette-py on a freshly written synthetic build, writes
its fingerprints (never Tavern's) and then compares Tavern with them. The live run checks the upstream revision and
compares actual decoded bytes and canonical rows, as well as the saved digests.
Each output line gives Tavern's count/digest first, then the live or saved
referee's. On a live disagreement it prints the unequal rows (including their
multiplicity), or the first differing byte offset for raw data, and exits 1.

## What is compared

| Item | Representation |
| --- | --- |
| Build and CDN configs | One row per field of Tavern's typed config structs present in the build. List values retain their original order, including all archive IDs and index sizes. |
| BLTE objects | MD5 and length of the raw decoded EN, IN, every recorded archive range and the loose object (five in the recording, eleven in the synthetic build). |
| EN | Every CKey/EKey pair from every content page. |
| IN tags | Ordinal in the manifest, name, type, SHA-256 of the entire tag mask including padding. |
| IN selection | Original UTF-8 path, CKey, decoded size, one row per path. Cascette applies the intersection of OSX, enUS and Production to its decoded tags. The CLI side combines the source paths in `tavern plan --region eu --locale enUS --fixtures … --json` from both `files` and `dropped`. |
| Archive indexes | One row per EKey, offset and encoded size, separately for each recorded archive index (three in each build). |

Rows use UTF-8, tab separators, decimal integers, lowercase hex and one LF
per row. SHA-256 covers the entire dump in bytewise sorted order, duplicates
included. `dump.cpp` links the selected build's static engine and prints values
the CLI omits. Each run compiles the helper in a new temporary directory.
No target in Tavern's build links the referee.

## Reproduce the baseline and gate decision

To inspect the external rows directly, use the same pinned installation:

```sh
out="$(mktemp -d)"
PYTHONPATH="$TAVERN_REFEREE_DIR/cascette" "$TAVERN_REFEREE_DIR/cascette-env/bin/python" \
    -B tools/referee/cascette_dump.py build/recordings/37.0.2.256589.255790-eu "$out"
LC_ALL=C sort "$out/pairs" | sha256sum
wc -l "$out/pairs" "$out/selected"
md5sum "$out"/*.decoded
```

Use the offline check after the gate's clean build. This is the proposed
standalone line for `bin/check`, using its existing `stage` and `report`
functions. The offline command took about 2.5 seconds including compilation
on the project machine. A full live comparison is available for changes to
the capture or parsers without adding the upstream Python environment to CI.

```sh
if stage referee "$ROOT/tools/referee/run" --offline --build "$CHECK/build"; then report referee PASS "offline fixture digests"; else report referee FAIL "offline fixture comparison failed"; fi
```
