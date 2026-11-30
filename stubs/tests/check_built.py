#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check built stand-ins against the listing they were generated from.

  check_built.py OUT_DIR IMPORTS.json

For every stand-in library: the shared object loads (dlopen, no undefined
symbol), it exports exactly the functions the game imports from its modules
(nothing missing, nothing extra, none of the private helpers), each dllmap
line names a target that was built, and every function the table describes
is marked so in the manifest. Prints one line per check and a summary.

The store stand-in's create call must answer NULL: the game then closes the
shop. Any object here would turn "shop closed" into a shop that waits
forever, since a zeroed result structure reads as success to the game (see
the comment at that function in behaviour.toml).
"""

import ctypes
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import stubgen  # noqa: E402


STORE_LIBRARY = "blz_commerce_sdk_plugin"
STORE_CREATE = "CSharp_BlizzardfCommerce_blz_commerce_create___"


def exported(path):
    output = subprocess.run(["nm", "-D", "--defined-only", str(path)], capture_output=True, text=True,
                            check=True).stdout
    return {line.split()[-1] for line in output.splitlines() if re.search(r" [TtWw] ", line)}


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
    lines = [line for line in (out / "dllmap.xml").read_text().splitlines() if line]
    dllmap_targets = {re.search(r'target="([^"]+)"', line).group(1) for line in lines}
    check(lines and dllmap_targets <= targets, f"{len(lines)} dllmap lines, each to a built stand-in")
    check(all(re.fullmatch(r'<dllmap dll="[^"]+" target="[A-Za-z0-9_]+" os="!windows"/>', line) for line in lines),
          "dllmap lines are well formed")
    print(f"{passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
