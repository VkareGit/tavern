<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Stand-ins for the game's macOS-only native libraries

The game's managed code is the macOS build. Through P/Invoke it names native
libraries that do not exist on Linux: macOS frameworks (CoreFoundation,
Security, ...) and the `.bundle` plug-ins of `Hearthstone.app`
(`OSXWindowManagement`, `blz_commerce_sdk_plugin`, ...). This directory
generates a Linux shared object for each of them, from the game's own import
list, so a game update that adds a function cannot break the stand-ins.

Sources: the game's own import list (`tools/list_native_imports.py`, read
from the .NET metadata of its DLLs per ECMA-335), the IL of the functions
that call each import, the stand-ins of a working Linux install read with
`objdump`, and trials of the game started headless with
`MONO_LOG_LEVEL=debug MONO_LOG_MASK=dll` (`stubs/game-test`). No Blizzard
file is modified: a `dllmap` line in Mono's config sends a name to the
stand-in in `Plugins/`.

## Files

| File | What it is |
| --- | --- |
| `behaviour.toml` | The reviewed table: every imported module classified (stand-in or not, with the reason), and the C body of every function whose behaviour is known, with its source. |
| `stubgen.py` | The generator: `generate`, `diff`, `install`, `snapshot`. |
| `runtime/stub_runtime.h` | Helpers every generated source includes (export macro, first-call line). |
| `runtime/stub_fields.h` | The storage behind SWIG's field accessors, included where the generator finds them. |
| `runtime/tavern_defaults.c` | The default answers (`libtavern-defaults.so`) Tavern's installer gives functions a later game version imports and these stand-ins lack. |
| `imports/current.json` | The stored import listing of the installed game version (Blizzard's DLLs as shipped): for each import its assembly, module, entry point, flags and signature, and the value types the signatures name. The managed type and method of each import are left out (`snapshot` drops them); nothing here needs them. |
| `build` | Generates and compiles everything into `build/stubs/`. |
| `test` | Unit tests, build, export check, CoreFoundation and stored-field behaviour tests under ASan/UBSan and TSan, NativeApiMac readings against the system's. |
| `game-test` | Starts the real game headless on a throwaway copy with the generated stand-ins. |

## How a function is generated

* In the table: its prototype and body from `behaviour.toml`, preceded by one
  stderr line on the first call:
  `[tavern-stub] CoreFoundation: first call of CFRelease (behaviour table)`.
* Not in the table: a default chosen by the return type (0, NULL, false, a
  zeroed struct, nothing for void) that also zeroes `[Out]` arguments of a
  primitive or enum type, and on the first call writes
  `[tavern-stub] WARNING blz_commerce_sdk_plugin: first call of X, which the behaviour table does not know; returning 0`.

* A SWIG struct accessor pair, `<prefix>_<member>_set___(object, value)` and
  `<prefix>_<member>_get___(object)`, found by name alone: a stored field
  (`runtime/stub_fields.h`). The getter returns what the setter last wrote on
  the same object; a NULL object stores nothing and reads 0. The value's type
  comes from the managed declarations of both functions: integers and
  pointer-wide values are kept as they are, strings are copied when set and
  handed back through the string callback the game registered, as SWIG's own
  wrappers do (Mono frees a returned string with its own allocator). The
  `new_<struct>___` and `delete_<struct>___` of a struct with stored fields
  make a distinct object and forget its fields. A pair whose type cannot be
  told (the two sides disagree, a wide string, a getter without a setter, ...)
  keeps the default; the manifest lists each with the reason under
  `stored_fields.skipped`. In the stored listing: 125 pairs of
  `blz_commerce_sdk_plugin` are stored fields, 5 getters without a setter are
  not. Of the 125, 26 are set through a `HandleRef` and read back as an
  `IntPtr`: a pointer member or an embedded struct, which the managed side
  cannot tell apart; both are kept as the pointer that was set.

With `-logFile`, Unity sends native stderr into the game's log, so these lines
appear in `Player.log` among the game's own.

## Functions a later game version adds

A released Tavern carries stand-ins generated from the listing of its time.
When a game update imports a function they do not export, Tavern's installer
(`src/launch/standins.h`) answers it without a new release: every built set
also holds `libtavern-defaults.so` (`runtime/tavern_defaults.c`), whose
exports `tavern_default_0` to `tavern_default_255` each return 0 in RAX and
0.0 in XMM0, which is the right answer for a function returning nothing, an
integer, a bool, an enum, a pointer, a float or a double. The installer reads
each import's return type from the method's signature in the game's DLLs,
numbers the functions that lack a stand-in in order, and writes one entry per
function into the same dllmap block:

```
<dllmap dll="NativeApiMac" os="!windows"><dllentry dll="tavern-defaults" name="T5_RequestAgeSignals" target="tavern_default_0"/></dllmap>
```

The entries come before the library lines, and a module the stand-ins answer
by name gets a line mapping it to its own stand-in after them: Mono reads the
config's entries newest first and takes the first library it meets for a
module as the library of every function, so an entry after the library line
sent the module's other functions to the defaults library too (measured on
the game's own Mono, Unity 6000.3.25f1). The record `.tavern-stand-ins.json`
lists each answer, the install's output and `tavern launch --check` print
them, and the first call writes
`[tavern-stub] WARNING tavern-defaults: first call of T5_RequestAgeSignals of NativeApiMac, which the stand-ins do not have; returning 0`.

No answer is given to a function that returns a struct by value (its layout
decides where the answer goes) or whose return type cannot be read, nor in a
module Mono can find a real library for (one Mono's own config maps, a Linux
or Windows library name): the record names each with the reason, and Mono
raises `EntryPointNotFoundException` if the game ever calls it. Only a set
without the defaults library, or more such functions than it has answers,
makes the install refuse; the window then says that a newer Tavern is needed
and offers its releases page.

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
GAME_TEST=1 bin/check              # the gate with the game test as its gametest stage
```

`stubs/game-test` needs a game copy (not in git; without one the test prints
`game-test: SKIP` and passes): `reference/current`, a Tavern install of the
current game version, when it is there, else `reference/game`, the earlier
launcher's install of an earlier version. For a Tavern install it takes
Blizzard's MD5 of the three DLLs it checks from the install's own record
(`.tavern/install.json`), so a new game version needs nothing but a new
install there. `bin/check` runs it only
with `GAME_TEST=1`, on the stand-ins its `stubs` stage built, and
`bin/watch-game-version` runs it after it sees a new game version.

After a game update: players need nothing (see "Functions a later game
version adds"). For the next release, `stubs/build --game <new install>`
prints what changed per library and names the behaviour-table entries to
review; new functions get generated defaults, and `--update-snapshot` stores
the new listing.

## NativeApiMac

The five byte counts are real readings, in bytes, as the game's managed code
expects them (`Blizzard.T5.NativeApis.dll` divides them by 10^6 for the
`*_mb` metrics its performance monitor reports; the table's prelude names the
methods): free and used space of the game directory's file system from
`statvfs(3)`, `MemAvailable` from `/proc/meminfo`, the process's `VmRSS`, and
`RssAnon + VmSwap` as the footprint, from `/proc/self/status`. A reading that
fails gives 0, as the stand-in always did. `stubs/test` compares them with
`df`, `free` and `ps`.

`T5_RequestAgeSignals` (since Hearthstone 37.2) calls the callback it is
given at once with the request id and outcome 0, which the game's
`AppleAgeSignalsConverter.ToResult` reads as "unsupported". Only the game's
mobile login asks for age signals; the table's comment has the reading of
the IL.

## The token

`CFPreferencesCopyAppValue` returns `<game dir>/token` (relative to the working
directory) as CFData only for the key `Launch Options/WTCG/WEB_TOKEN` of the
application `net.battle`, the one the game reads its login token from. Every
other key (the game also asks for `LOCALE` and `REGION`) has no value, and the
game takes those from `client.config`. Each lookup writes one stderr line with
the key and the outcome, never the token's bytes.
