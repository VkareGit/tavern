# Tavern

Tavern is a small desktop program for playing Hearthstone on a Linux machine.
It fetches the game, keeps it current, signs you in and presses Play for you;
there is no Battle.net client and no Windows compatibility layer involved.

It is a personal project. Blizzard has nothing to do with it and does not
support it.

Where it stands today: everything below works from the window and from the
command line (`tavern` opens the window; every other command runs without a
display). The board (`backlog board`) tracks what is still open.

## Commands

```sh
tavern                      # open the window
tavern status               # what is installed, the newest version, login and game state
tavern install --game-dir DIR
tavern verify  --game-dir DIR [--deep]
tavern launch  --game-dir DIR
tavern selftest --game-dir DIR   # start the game headless and check a healthy start
tavern logout --game-dir DIR     # remove the saved Battle.net login
tavern help                 # every command with its options; --json works for all
```

## Install

On Arch or Omarchy, from this checkout:

```sh
bin/install                # build the package, check it, install it with pacman
```

It builds `tavern-<version>-1-x86_64.pkg.tar.zst` with `makepkg` (about a
minute), lists what is in it, runs the unpacked program without a display
(`tavern version`, `tavern help`, `tavern status --offline`), validates the
desktop entry, and then runs `sudo pacman -U` on the package and its `-debug`
package: that is the one place it asks for your password (and `makepkg -s`
asks too if a dependency is missing). Everything it writes stays in
`build/makepkg/`. Run it again after any change; the new package replaces
the old one. `bin/install --no-install` stops before pacman and needs no
password.

Then start Tavern from the app launcher (Super + Space, "Tavern") or run
`tavern` in a terminal; the headless commands work the same as from the
checkout.

The package installs:

| Path | What |
| --- | --- |
| `/usr/bin/tavern` | a link to `/usr/lib/tavern/tavern` |
| `/usr/lib/tavern/tavern` | the program |
| `/usr/lib/tavern/stubs/` | the stand-in libraries, built when the package is |
| `/usr/share/applications/tavern.desktop` | the launcher entry |
| `/usr/share/icons/hicolor/*/apps/tavern.*` | the icon (`design/icon`) |
| `/usr/share/licenses/tavern/LICENSE` | the licence |

`sudo pacman -R tavern tavern-debug` removes only those files and the debug
symbols. It leaves everything that is yours, listed in the next section: the
settings in `~/.config/tavern`; the game, its own home, the saved login
`.hearthstone.tavern-token` and the game's side directory
`.hearthstone.tavern` in `~/.local/share/tavern`; and the download store in
`~/.cache/tavern`. Delete those directories by hand to remove Tavern
completely (the game folder holds many gigabytes and the login token). An
upgrade (`bin/install` again) keeps them too.

## Where Tavern keeps things

| What | Default | Option of `tavern open` |
| --- | --- | --- |
| Settings | `$XDG_CONFIG_HOME/tavern/settings.json` | `--settings` |
| Game | `$XDG_DATA_HOME/tavern/hearthstone` | `--game-dir` |
| The game's own home | `$XDG_DATA_HOME/tavern/game-home` | `--home` |
| Download store | `$XDG_CACHE_HOME/tavern/store` | `--store` |
| Stand-in libraries | `stubs/` next to the program: `build/stubs` in the checkout, `/usr/lib/tavern/stubs` when installed | `--stand-ins` |

Two things live beside the game directory, in its parent: the saved login
(`.<name>.tavern-token`, readable only by you; `<game>/token` is a link to
it, so an update can neither bring back an old login nor lose a new one) and,
while an install runs, the side directory `.<name>.tavern`.

## What happens when you press Install and Play

1. Tavern asks Blizzard which build is current for your region and reads
   that build's file list. Out of the 47 000 entries it picks the ones a
   desktop install in your language needs.
2. Each file is downloaded, decoded and compared with the checksum Blizzard
   publishes for it. Nothing is placed in the game folder until it matches.
   The new version is put together beside the old one and swapped in with a
   single rename, so an interrupted update leaves the previous version
   playable.
3. The game is built with the Unity engine, and its files say which engine
   version they need. Tavern gets the matching Linux player from Unity's own
   download service (an 81 MB module) and checks it the same way.
4. The game expects a handful of system libraries that only exist on a Mac.
   Tavern generates small replacements from the list of functions the game
   actually asks for, and regenerates them when that list changes.
5. Signing in happens on Blizzard's page inside the window. Tavern keeps only
   the sign-in token Blizzard hands back, stored the way the game reads it.
6. Play checks once more that the install is sound and current, then starts
   the game in its own home folder so it does not write into yours.

## Layout

| Path | Contents |
| --- | --- |
| `backlog/` | tasks, decisions and documents (Backlog.md) |
| `bin/` | scripts: `build`, `test`, `check`, `install`, `reference-manifest`, `record-fixtures` |
| `pkgbuild/` | the Arch package: `PKGBUILD` and `tavern.desktop` |
| `design/` | the icon set and the illustrations, drawn for Tavern |
| `tavern.pro` | top-level qmake project: the engine, the command line, the tests |
| `common.pri`, `.qmake.conf` | settings every project shares: C++20, warnings as errors, sanitizer switch |
| `mkspecs/features/` | qmake feature that passes Qt's headers as system headers |
| `src/engine/` | the headless engine, a static library: byte reader, command line |
| `src/cli/` | `main.cpp` of the `tavern` command, which only calls the engine |
| `tests/<area>/` | Qt Test binaries, `tst_<area>`, linked against the engine |
| `tests/fuzz/` | libFuzzer harnesses, built with clang by `bin/check` |
| `fixtures/ngdp/` | recorded server responses, one directory per game build |
| `fixtures/reference-manifest.tsv` | every file of the reference install: MD5, size, path |
| `reference/` | copy of a working install and the Unity player (not in git) |
| `build/` | everything the build writes (not in git) |

The code departs from the flat `src/` of the Omarchy app layout in one way:
the engine is a static library in `src/engine/` that the `tavern` command,
the tests and, later, the window all link. Everything Tavern does is an
engine command, so the window stays a thin client and the tests exercise
exactly the code the command line runs, without compiling the sources a
second time.

## Building and checking

Needs `qmake6` (Qt 6), `make` and `g++`; `clang++` with libFuzzer for the
fuzz stage of the gate.

```sh
bin/build                  # build into build/; the program is build/tavern
bin/test                   # build, run every Qt Test binary offscreen, smoke-run tavern without a display
bin/check                  # the gate: clean -Werror build, tests, tests under ASan+UBSan, 30 s of fuzzing split over every harness
FUZZ_SECONDS=300 bin/check # the same with a longer fuzz run
FUZZ_EACH=600 bin/fuzz     # only the fuzzers, every harness for 600 s (FUZZ_JOBS at once)
build/tavern --help        # the commands; each one takes --json
```

`bin/check` prints one line per stage and exits 0 only if every stage that
ran passed; a stage it cannot run (no libFuzzer) is shown as `SKIP` with the
reason. Full logs are in `build/check/logs/`, the fuzz corpus grows in
`build/fuzz-corpus/`, and inputs that crashed the fuzzer land in
`build/fuzz-crashes/`.

## Scripts

```sh
bin/record-fixtures        # record what Blizzard's servers send for the current build
bin/watch-game-version     # ask Blizzard for the current version; record a new one and run every parser and the plan on it
bin/reference-manifest     # list the reference install with sizes and MD5 sums
```

`tools/systemd/` holds a user service and timer that run
`bin/watch-game-version` once a day (templates; nothing installs them), and
`tools/fake_patch_service.py` serves a recorded build locally, optionally
under a new version name, to rehearse a game update without Blizzard.

## Board

```sh
backlog board              # in the terminal
backlog browser            # in the browser, http://127.0.0.1:6420
```

## Licence

Tavern is free software under the GNU General Public License, version 3 or
(at your option) any later version (`GPL-3.0-or-later`); the full text is in
`LICENSE`. Whoever passes Tavern on, changed or not, passes the source on
under the same licence. It comes without any warranty.

What Tavern is built on, all compatible with GPL-3.0:

| Part | Licence | Used for |
| --- | --- | --- |
| Qt 6 (Base, Declarative, Wayland, WebEngine) | LGPL-3.0 or GPL-3.0; WebEngine includes Chromium under BSD-style licences | the program, the window, the sign-in page |
| zlib | zlib licence | unpacking what the servers send |
| OpenSSL (libcrypto) | Apache-2.0 | MD5 sums and the login file's cipher |
| Illustrations and icon in `design/` | made for Tavern, same licence as the program | the window, the launcher entry |

None of these is copied into this repository; the package depends on the
system's libraries. The game's files are Blizzard's: Tavern downloads them
from Blizzard's servers to your computer and none of them is part of Tavern.

