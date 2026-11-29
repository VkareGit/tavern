# Stand-ins for the game's macOS-only native libraries

The game's managed code is the macOS build. Through P/Invoke it names native
libraries that do not exist on Linux: macOS frameworks (CoreFoundation,
Security, ...) and the `.bundle` plug-ins of `Hearthstone.app`
(`OSXWindowManagement`, `blz_commerce_sdk_plugin`, ...). This directory
generates a Linux shared object for each of them, from the game's own import
list, so a game update that adds a function cannot break the stand-ins.

Specification: Backlog doc-6 (what the game imports and what each function
must return), doc-7 (the token), doc-8 (the headless start), decision-9 (no
Blizzard file is modified: a `dllmap` line in Mono's config, the stand-in in
`Plugins/`).

## Files

| File | What it is |
| --- | --- |
| `behaviour.toml` | The reviewed table: every imported module classified (stand-in or not, with the reason), and the C body of every function whose behaviour is known, with its source. |
| `stubgen.py` | The generator: `generate`, `diff`, `install`, `snapshot`. |
| `runtime/stub_runtime.h` | Helpers every generated source includes (export macro, first-call line). |
| `imports/current.json` | The stored import listing of the installed game version (Blizzard's DLLs as shipped). |
| `build` | Generates and compiles everything into `build/stubs/`. |
| `test` | Unit tests, build, export check, CoreFoundation behaviour test under ASan/UBSan. |
| `game-test` | Starts the real game headless on a throwaway copy with the generated stand-ins. |

## How a function is generated

* In the table: its prototype and body from `behaviour.toml`, preceded by one
  stderr line on the first call:
  `[tavern-stub] CoreFoundation: first call of CFRelease (behaviour table)`.
* Not in the table: a default chosen by the return type (0, NULL, false, a
  zeroed struct, nothing for void) that also zeroes `[Out]` arguments of a
  primitive or enum type, and on the first call writes
  `[tavern-stub] WARNING blz_commerce_sdk_plugin: first call of X, which the behaviour table does not know; returning 0`.

With `-logFile`, Unity sends native stderr into the game's log, so these lines
appear in `Player.log` among the game's own.

Overloads of one entry point (the same function imported by several
assemblies with different managed types) become one C function with the
widest return type. Every export uses an assembler label, so names that clash
with libc (`dlopen` of `/usr/lib/libSystem.dylib`) or are not C identifiers
are fine.

## Modules

* A module in `[library.*]` gets `Plugins/lib<target>.so`; each module name
  other than `<target>` gets `<dllmap dll="MODULE" target="TARGET" os="!windows"/>`.
* A module in `[not_stubbed]` gets nothing (Linux libraries Mono maps itself,
  Windows-only names, and libraries that are missing on macOS too).
* A module in neither: a macOS absolute path (`/System/Library/...`,
  `/usr/lib/*.dylib`) still gets a default stand-in, since it can never load on
  Linux; anything else gets nothing. Both cases are warnings (`--strict` fails),
  and they show in the diff after an update.

## Commands

```
stubs/build                        # from imports/current.json into build/stubs
stubs/build --game DIR             # read the listing from the game in DIR, report the
                                   # difference from imports/current.json, then build
stubs/build --game DIR --update-snapshot   # accept the new listing
stubs/stubgen.py diff OLD.json NEW.json    # added (+), removed (-), changed (~) per library
stubs/stubgen.py install build/stubs GAME_DIR
stubs/test                         # the generator's own tests
stubs/game-test [--token]          # the real game, headless, on a /tmp copy
```

After a game update: `stubs/build --game <new install>` prints what changed per
library and names the behaviour-table entries to review; new functions get
defaults automatically.

## The token

`CFPreferencesCopyAppValue` returns `<game dir>/token` (relative to the working
directory) as CFData only for the key `Launch Options/WTCG/WEB_TOKEN` of the
application `net.battle`, the one the game reads its login token from. Every
other key (the game also asks for `LOCALE` and `REGION`) has no value, and the
game takes those from `client.config`. Each lookup writes one stderr line with
the key and the outcome, never the token's bytes.
