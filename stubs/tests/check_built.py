#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check built stand-ins against the listing they were generated from.

  check_built.py OUT_DIR IMPORTS.json

For every stand-in library: the shared object loads (dlopen, no undefined
symbol), it exports exactly the functions the game imports from its modules
(nothing missing, nothing extra, none of the private helpers), each dllmap
line names a target that was built, and every function the table describes
is marked so in the manifest. Prints one line per check and a summary.

The defaults library (runtime/tavern_defaults.c) loads, exports exactly
tavern_default_0 to tavern_default_<answers - 1>, answers 0 as an integer
and 0.0 as a double, and names the function from the installer's record on
its first call (one stderr line), read three directories above itself.

The store stand-in's create call must answer NULL: the game then closes the
shop. Any object here would turn "shop closed" into a shop that waits
forever, since a zeroed result structure reads as success to the game (see
the comment at that function in behaviour.toml).
"""

import ctypes
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import stubgen  # noqa: E402


STORE_LIBRARY = "blz_commerce_sdk_plugin"
STORE_CREATE = "CSharp_BlizzardfCommerce_blz_commerce_create___"


def exported(path):
    output = subprocess.run(["nm", "-D", "--defined-only", str(path)], capture_output=True, text=True,
                            check=True).stdout
    return {line.split()[-1] for line in output.splitlines() if re.search(r" [TtWw] ", line)}


# Run in a child, so its stderr can be read: loads the defaults library from
# a game-shaped tree, calls two answers twice each, prints what they returned.
CALLER = """
import ctypes, sys
library = ctypes.CDLL(sys.argv[1])
first = getattr(library, "tavern_default_" + sys.argv[2])
first.restype = ctypes.c_long
other = getattr(library, "tavern_default_" + sys.argv[3])
other.restype = ctypes.c_double
print(first(), first(), other(), other(), flush=True)
"""


def check_defaults(out, manifest, check):
    defaults = manifest.get("defaults")
    check(defaults is not None and defaults["file"] == f"lib{stubgen.DEFAULTS_TARGET}.so"
          and defaults["answers"] == stubgen.DEFAULT_ANSWERS, "the manifest names the defaults library")
    if defaults is None:
        return
    path = out / "lib" / defaults["file"]
    wanted = {f"tavern_default_{n}" for n in range(defaults["answers"])}
    symbols = exported(path)
    check(symbols == wanted, f"{defaults['file']} exports exactly tavern_default_0 to tavern_default_{defaults['answers'] - 1}"
          + (f" (missing {sorted(wanted - symbols)[:3]}, extra {sorted(symbols - wanted)[:3]})" if symbols != wanted else ""))
    with tempfile.TemporaryDirectory(prefix="tavern-defaults-") as temporary:
        game = Path(temporary)
        plugins = game / "Bin/Hearthstone_Data/Plugins"
        plugins.mkdir(parents=True)
        shutil.copy2(path, plugins / defaults["file"])
        # The record as Tavern's installer writes it (QJsonDocument::Indented,
        # keys sorted); answer 7 is recorded, answer 9 is not.
        record = {"defaults": [{"answer": "tavern_default_7", "function": "T5_NewFunction",
                                "module": "/System/Library/Frameworks/New.framework/New", "returns": "integer"}]}
        (game / ".tavern-stand-ins.json").write_text(json.dumps(record, indent=4))
        run = subprocess.run([sys.executable, "-I", "-c", CALLER, str(plugins / defaults["file"]), "7", "9"],
                             capture_output=True, text=True, timeout=30)
        answered = run.returncode == 0 and run.stdout.split() == ["0", "0", "0.0", "0.0"]
        check(answered, "the answers return 0 and 0.0"
              + ("" if answered else f" (got {run.stdout.strip()!r}, stderr {run.stderr.strip()[:300]!r})"))
        lines = [line for line in run.stderr.splitlines() if line.startswith("[tavern-stub]")]
        check(lines == ["[tavern-stub] WARNING tavern-defaults: first call of T5_NewFunction of "
                        "/System/Library/Frameworks/New.framework/New, which the stand-ins do not have; returning 0",
                        "[tavern-stub] WARNING tavern-defaults: first call of default answer 9, which the stand-ins "
                        "do not have; returning 0"],
              "one line on each answer's first call, naming the recorded function" + ("" if len(lines) == 2 else f" ({lines})"))


def main():
    out, imports = Path(sys.argv[1]), Path(sys.argv[2])
    manifest = json.loads((out / "manifest.json").read_text())
    listing = stubgen.load_listing(imports)
    table = stubgen.load_table()
    passed = failed = 0

    def check(ok, what):
        nonlocal passed, failed
        print(f"{'PASS' if ok else 'FAIL'}  {what}")
        passed += bool(ok)
        failed += not ok

    wanted = {}
    for item in listing["imports"]:
        name, _ = stubgen.classify(item["module"], table)
        if name:
            wanted.setdefault(name, set()).add(item["entry_point"])
    check(set(wanted) == set(manifest["libraries"]), f"one stand-in per stubbed library ({len(wanted)})")
    targets = set()
    for name, library in sorted(manifest["libraries"].items()):
        path = out / "lib" / library["file"]
        targets.add(library["target"])
        try:
            ctypes.CDLL(str(path), mode=ctypes.RTLD_LOCAL)
            loads = True
        except OSError as error:
            loads = False
            print(f"      {error}")
        check(loads, f"{library['file']} loads")
        symbols = exported(path)
        missing = wanted.get(name, set()) - symbols
        extra = symbols - wanted.get(name, set())
        check(not missing and not extra,
              f"{library['file']} exports exactly the {len(wanted.get(name, ()))} imported functions"
              + (f" (missing {sorted(missing)[:5]}, extra {sorted(extra)[:5]})" if missing or extra else ""))
        known = set(table["libraries"].get(name, {}).get("function", {})) & wanted.get(name, set())
        marked = {f for f, how in library["exports"].items() if how == "table"}
        check(marked == known, f"{library['file']}: {len(known)} functions from the behaviour table")
    store = manifest["libraries"].get(STORE_LIBRARY)
    check(store is not None and store["exports"].get(STORE_CREATE) == "table",
          f"{STORE_CREATE} is answered by the behaviour table")
    if store is not None:
        library = ctypes.CDLL(str(out / "lib" / store["file"]), mode=ctypes.RTLD_LOCAL)
        create = getattr(library, STORE_CREATE)
        create.restype = ctypes.c_void_p
        create.argtypes = []
        made = create()
        check(made is None, f"{STORE_CREATE} returns NULL (got {made!r}), so the game shows the shop as closed")
    check_defaults(out, manifest, check)
    lines = [line for line in (out / "dllmap.xml").read_text().splitlines() if line]
    dllmap_targets = {re.search(r'target="([^"]+)"', line).group(1) for line in lines}
    check(lines and dllmap_targets <= targets, f"{len(lines)} dllmap lines, each to a built stand-in")
    check(all(re.fullmatch(r'<dllmap dll="[^"]+" target="[A-Za-z0-9_]+" os="!windows"/>', line) for line in lines),
          "dllmap lines are well formed")
    print(f"{passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
