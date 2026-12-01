<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Building and checking

For anyone who wants to build Tavern from source, change it, or run the
checks that say whether a change is finished.

## What it needs

- Qt 6.8 or newer: Base, Declarative, Wayland and WebEngine, with `qmake6`
  (built and tested with Qt 6.8.2 on Debian 13, 6.10.2 on Ubuntu 26.04
  and 6.12 on Arch);
- a C++20 compiler and `make` (GCC 14 is the oldest that has built it);
- OpenSSL's libcrypto and zlib;
- Python 3.11 or newer and a C compiler, for the stand-in libraries;
- `clang++` with libFuzzer, for the fuzz stage of the gate (it is skipped
  without them).

## Building

```sh
git clone https://github.com/VkareGit/tavern.git
cd tavern
bin/build                  # build into build/; the program is build/tavern
build/tavern help          # the commands; each one takes --json
```

The program is `build/tavern` and its stand-in libraries are
`build/stubs`. On Arch, `bin/install` builds the package and installs it
([packaging.md](packaging.md#the-arch-package)).

## The gate

```sh
bin/test                   # build, run every Qt Test binary offscreen, smoke-run tavern without a display
bin/check                  # the gate (below)
tests/workdir/run          # only the work-directory stage
FUZZ_SECONDS=300 bin/check # the same with a longer fuzz run
FUZZ_EACH=600 bin/fuzz     # only the fuzzers, every harness for 600 s (FUZZ_JOBS at once)
```

`bin/check` is the single gate that says whether work is finished. It
prints one line per stage and exits 0 only if every stage that ran passed:

| Stage | What |
| --- | --- |
| `workdir` | no script empties a directory that is not its own (`tests/workdir/run`) |
| `build` | a clean build, warnings as errors |
| `test` | the Qt Test binaries and the display-less smoke run |
| `window` | the window's tests and screenshots, from that run: one per state, language and accent, the right-to-left one and one at scale 2 |
| `referee` | what the engine reads from the synthetic build (and a recorded one, where present) against the digests of an independent implementation, cascette-py |
| `stubs` | the stand-in generator's own tests ([stubs/README.md](../stubs/README.md)) |
| `package` | `bin/install --lint`: the PKGBUILD, the desktop entry and the packaged files |
| `aur` | `packaging/aur/generate --check`: the AUR recipes are what the generator makes |
| `readme` | `bin/readme-screenshots --check`: the README's pictures and legends match their definition ([below](#the-readmes-pictures)) |
| `links` | `bin/check-doc-links`: every relative link, anchor and image of README.md and docs/*.md leads somewhere |
| `reuse` | `reuse lint`: every file's copyright and licence (skipped without the tool; `tools/get-tool reuse` puts it in `build/tools`) |
| `killtest` | SIGKILL at random moments of an install and an update; the game folder must hold the old or the new build after every kill |
| `gamefiles` | the tests of the game's own files (`tests/game/run`) |
| `sanitize` | a clean build and the same tests under AddressSanitizer and UndefinedBehaviorSanitizer |
| `fuzz` | every libFuzzer harness, 30 s of wall-clock time in all by default |
| `gametest` | only with `GAME_TEST=1`: the game started without a window on the stand-ins just built |

A stage it cannot run (no libFuzzer) is shown as `SKIP` with the reason, and
every check skipped inside a stage is listed under the summary. Full logs
are in `build/check/logs/`, the fuzz corpus grows in `build/fuzz-corpus/`,
and inputs that crashed the fuzzer land in `build/fuzz-crashes/`.

Every script and test program that empties a directory (`bin/build
--clean`, `TAVERN_CHECK_DIR`, the kill test, `stubs/build --out`, ...)
refuses one that is not its own work directory (`tools/workdir.py`: a
marker file, or a new or empty directory) and leaves it untouched. Give
each concurrent run its own directory:
`TAVERN_CHECK_DIR=build/check-<name> bin/check`.

## Synthetic builds and recordings

The tests of the network formats (the patch service's tables, the configs,
BLTE, the encoding table, the install manifest, archive indexes, the plan
and the download layer) run on synthetic builds: a made-up game written by
`tests/synthetic` from the public format descriptions
(<https://wowdev.wiki/TACT>, <https://wowdev.wiki/BLTE>), the same bytes on
every machine for a given seed. It has what the real data exercises: BLTE
objects of one to a dozen chunks, stored and zlib mixed; encoding table
pages with several ESpecs; install manifest tags that select by platform,
region, locale and channel as the real one does; several archives whose
members are fetched by byte range; loose objects and their index; and an
update that changes, removes and adds files. Two separate readers check
what the generator writes (`tests/generator`):
`tools/verify_fixture_formats.py` measures every number the generator
declares in a build's `expected.json`, and `bin/record-fixtures`, recording
the synthetic build from a local server, writes the same files byte for
byte. `tools/referee` compares the engine with cascette-py on it.

```sh
build/tests/synthetictool/tavern-synthetic-build --out DIR   # write the builds as recordings
tools/fake_patch_service.py --fixture DIR/0.1.0.1001.1-eu    # and serve one like the patch service and CDN
```

Recordings of Blizzard's servers are not part of the repository.
`bin/record-fixtures` writes one into `build/recordings/<version>-<region>/`
(`TAVERN_RECORDINGS` names another place), and `bin/reference-manifest`
writes the reference install's file list beside them. With a recording
present, every test that holds for any build runs on it too, and the checks
that hold the hand-checked numbers of the recorded build
`37.0.2.256589.255790-eu` run; without one they skip with one line that
says what they need, and `bin/check` lists every skip under its summary.
Unity's excerpts (its release API's answer and the first bytes, table of
contents and payload head of the player package for 6000.3.11f1) are
recorded the same way, by `tests/unity/record-excerpts` into
`build/recordings/unity/`; the Unity tests and fuzz seeds otherwise run on
packages generated in the same shape (`tests/unity/testpackages.h`).

## The stand-ins and the game test

The replacements for the Mac-only libraries live in `stubs/`
([stubs/README.md](../stubs/README.md)). The `stubs` stage of `bin/check`
runs their own tests; the game itself is started on them only when asked
for, because it takes longer and needs the game copy in `reference/game`,
which is not in git:

```sh
GAME_TEST=1 bin/check            # the gate plus the game started without a window on the stand-ins just built
stubs/build && stubs/game-test   # the same test on its own, on build/stubs
```

Without the game copy the stage shows `SKIP` and says so.
`bin/watch-game-version` runs the same test by itself whenever it sees a
new game version (`--game-test` runs it every time).

## The README's pictures

The pictures in the README come from the window's own tests, offscreen, in
English with the default accent and made-up data. The login step's picture
shows Battle.net's real login page, so only `--online` makes it again (it
loads the page from Battle.net in a sandbox with a throwaway home); without
it that picture stays as committed. What each picture shows and marks is
`docs/screenshots/callouts.json`: a state of `tests/app/states.json`, the
items to ring (by their object names in the window), the numbers beside
them and the legend's text.

```sh
bin/readme-screenshots           # make the pictures again and write their legends into README.md
bin/readme-screenshots --online  # the same, and the login step's picture from Battle.net's real page
bin/readme-screenshots --check   # whether the pictures and legends match the definition (the gate's readme stage)
```

The rings and numbers are drawn by `tests/app/callouts.cpp` from where the
items are on screen. A number takes the first place beside its ring that is
clear of every ring, every other number and every text of the window; with
none, the run fails instead of covering something. Each picture keeps its
entry of the definition in a PNG text chunk, which is what `--check`
compares, together with the README's blocks between `<!-- picture:FILE -->`
and `<!-- end picture:FILE -->`. Run `bin/readme-screenshots` after a change
to the window that the pictures show, and before a release.

## Other scripts

```sh
bin/record-fixtures        # record what Blizzard's servers send for the current build, into build/recordings
bin/watch-game-version     # ask Blizzard for the current version; record a new one and run every parser and the plan on it
bin/reference-manifest     # list the reference install with sizes and MD5 sums, beside the recordings
bin/compare-install DIR    # compare an install made by Tavern with Blizzard's manifest and the reference install
```

`tools/systemd/` holds a user service and timer that run
`bin/watch-game-version` once a day (templates; nothing installs them), and
`tools/fake_patch_service.py` serves a recorded or synthetic build locally,
optionally under a new version name, to rehearse a game update without
Blizzard (`--file-index` also serves a loose-object index of the recorded
loose objects, written by the script, since Blizzard's is not recorded).

## Layout

| Path | Contents |
| --- | --- |
| `bin/` | scripts: `build`, `test`, `check`, `fuzz`, `install`, `package-appimage`, `release`, `readme-screenshots`, `check-doc-links`, `compare-install`, `reference-manifest`, `record-fixtures`, `watch-game-version` |
| `pkgbuild/` | the Arch package: `PKGBUILD` and `tavern.desktop` |
| `packaging/` | the AppImage for other distributions, the AUR recipes (`packaging/aur`), and the version and the project's address (`packaging/project.env`) |
| `.github/workflows/` | the gate on every pull request and by hand (in an archlinux container; `packaging/ci/try-gate --like-docker` runs it here under the container's conditions), and the release of a tag |
| `docs/` | these pages; `docs/screenshots/` holds the README's pictures and their definition |
| `design/` | the icon set and the illustrations, drawn for Tavern |
| `tavern.pro` | top-level qmake project: the engine, the command line, the tests |
| `common.pri`, `.qmake.conf` | settings every project shares: C++20, warnings as errors, sanitizer switch |
| `mkspecs/features/` | qmake feature that passes Qt's headers as system headers |
| `src/engine/` | the headless engine, a static library: the byte reader, Blizzard's file formats, the install plan, the download store, the command line |
| `src/net/`, `src/fetch/`, `src/install/` | downloading, fetching a build's files, and installing, updating and verifying as one transaction |
| `src/unity/`, `src/game/`, `src/launch/` | the Unity player, the game's own files (login token, `client.config`, options, its home) and starting the game |
| `src/locations/` | the Tavern folder: where everything is, choosing and moving it |
| `src/releasecheck/`, `src/selfinstall/` | looking for a newer Tavern, and the AppImage's install on the computer |
| `src/app/`, `src/login/` | the window and the Battle.net login page, each a static library of its own |
| `src/cli/` | `main.cpp` of the `tavern` command, which only calls the libraries |
| `stubs/` | the generator and tests of the stand-in libraries |
| `tests/<area>/` | Qt Test binaries, `tst_<area>`, linked against the libraries they test |
| `tests/synthetic/` | the synthetic builds of a made-up game the tests stand on, a static library; `tests/synthetictool/` writes them to disk (`tavern-synthetic-build`), `tests/generator/` tests them |
| `tests/fuzz/` | libFuzzer harnesses, built with clang by `bin/check` |
| `tests/workdir/` | `run`: every script and test program refuses to empty a directory that is not its own |
| `tools/` | helpers of the scripts: `workdir.py` and `workdir.sh` (the work-directory check), the referee, the fake patch service |
| `reference/` | a copy of a working install and the Unity player (not in git) |
| `build/` | everything the build writes (not in git), and the recordings of Blizzard's and Unity's servers in `build/recordings/` |

Each area is a static library (the engine in `src/engine/`, the others
beside it) that the `tavern` command, the tests and the window all link.
Everything Tavern does is an engine command, so the window stays a thin
client and the tests exercise exactly the code the command line runs,
without compiling the sources a second time.

## Licences

Tavern is free software under the GNU General Public License, version 3 or
(at your option) any later version (`GPL-3.0-or-later`); the full text is in
[LICENSE](../LICENSE). Whoever passes Tavern on, changed or not, passes the
source on under the same licence. It comes without any warranty. Every
file's copyright and licence is in `REUSE.toml` and `LICENSES/`.

What Tavern is built on, all compatible with GPL-3.0:

| Part | Licence | Used for |
| --- | --- | --- |
| Qt 6 (Base, Declarative, Wayland, WebEngine) | LGPL-3.0 or GPL-3.0; WebEngine includes Chromium under BSD-style licences | the program, the window, the sign-in page |
| zlib | zlib licence | unpacking what the servers send |
| OpenSSL (libcrypto) | Apache-2.0 | MD5 sums and the login file's cipher |
| Illustrations and icon in `design/` | made for Tavern, same licence as the program | the window, the launcher entry |

None of these is copied into this repository; the package depends on the
system's libraries (the AppImage carries its Qt). The game comes straight
from Blizzard's servers; neither the program nor the repository ships any
of it. The repository holds no file of the game and no bytes recorded from
Blizzard's or Unity's servers, in its current tree or in its history. The
offline tests run on synthetic builds of a made-up game (`tests/synthetic`)
and generated Unity packages (`tests/unity`), and recordings of either
server stay on the machine that made them (`build/recordings`).

The repository does hold facts about the game, read from it or measured,
which Tavern needs to work with it: `tools/referee/recorded.json` (for 13
parts of one recorded build, the row counts, sizes and digests cascette-py
produced, so the referee can check that recording where it exists; numbers
and hashes, not the data), `stubs/imports/current.json` (the names and
signatures of the native functions the game's managed code calls, from
which the stand-ins are generated), `tools/game_options_keys.json` (names,
defaults and ranges of the options Tavern writes to the game's
`options.txt`) and constants in the code (the login file's cipher,
measured sizes).
