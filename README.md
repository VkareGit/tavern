<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Tavern

Tavern is a small desktop program for playing Hearthstone on a Linux machine.
It fetches the game, keeps it current, signs you in and presses Play for you;
there is no Battle.net client and no Windows compatibility layer involved.

It is a personal project. Blizzard has nothing to do with it and does not
support it.

Where it stands today: everything below works from the window and from the
command line (`tavern` opens the window; every other command runs without a
display).

## Commands

```sh
tavern                      # open the window (the first time it asks where the game goes)
tavern folder               # where everything is
tavern folder --set DIR     # choose the Tavern folder without the window
tavern folder --move DIR    # move it later, without downloading the game again
tavern folder --forget-move # stop waiting for a move whose disk is not connected
tavern folder --set DIR --replace  # start over with DIR while the chosen folder is missing
tavern status               # what is installed, the newest version, login and game state
tavern install
tavern verify [--deep]
tavern launch
tavern selftest             # start the game headless and check a healthy start
tavern login --status       # whether a login is saved and can be read for you (exit 0 saved, 3 none, 4 damaged)
tavern logout               # remove the saved Battle.net login
tavern store status         # what the download store holds (also prune, verify)
tavern version --check      # whether a newer Tavern is out (exit 0 this is the newest, 3 newer, 1 could not check)
tavern help                 # every command with its options; --json works for all
```

Every command finds the game, its home and the download store in the Tavern
folder: those are the defaults `tavern help` names for `--game-dir`, `--home`
and `--store`. Until a folder is chosen, a command that needs one says so and
stops; `--folder DIR` names a folder for one command, and `--game-dir`,
`--home`, `--store` and `--settings` name single places, as tests and test
installs do.

Ctrl+C (or SIGTERM) stops `install`, `verify` and `status` cleanly: every
download is cancelled, the game folder stays as it was, the command says it
was stopped on request and ends with status 130, and the next run continues
where it stopped. A second Ctrl+C ends it at once, which is just as safe.
Downloads never wait without end: a connection that goes silent for 20
seconds, or brings less than about 1 kB/s on average over 30 seconds, is
dropped and tried again on another server, and a download that broke after
its first 64 KiB goes on from the byte it reached instead of starting over.

`install` and `verify` print their progress as they go: what is downloaded,
and while files are checked, how many were compared by size and time and how
many bytes were read to compare them with Blizzard's checksums (with `--json`,
`progress` events of phase `fetch`, `check` or `hash`). The window shows the
same in its progress card.

## Install

Each release (see "Releases") has an AppImage for any x86-64 distribution
with glibc 2.39 or newer, the source archive and their SHA-256 sums on its
release page. On Arch there are two AUR recipes in `packaging/aur`:
`tavern` builds a release's source archive and `tavern-git` the newest
commit; both build the same way as the package below.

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
| `/usr/lib/tavern/libtavern-login.so` | the login page's part of the program, loaded only when the window logs in |
| `/usr/lib/tavern/stubs/` | the stand-in libraries, built when the package is |
| `/usr/share/applications/tavern.desktop` | the launcher entry |
| `/usr/share/applications/local.tavern.Login.desktop` | the entry that hands a login finished in the browser back to Tavern (see "Logging in") |
| `/usr/share/dbus-1/services/local.tavern.Login.service` | the same through D-Bus activation |
| `/usr/share/icons/hicolor/*/apps/tavern*` | the icon and its symbolic form (`design/icon`) |
| `/usr/share/licenses/tavern/LICENSE` | the licence |

`sudo pacman -R tavern tavern-debug` removes only those files and the debug
symbols. It leaves everything that is yours, listed in the next section: the
Tavern folder you chose on the first run (`~/.local/share/tavern` unless you
chose another; `tavern folder` prints it), which holds the game, its own
home, the saved login and the download store; the small settings file in
`~/.config/tavern`; and, if you logged in through the window, the record of
the login's field names in `~/.local/state/tavern`. Delete the Tavern folder
and those two directories by hand to remove Tavern completely (the folder
holds many gigabytes and the login token). An upgrade (`bin/install` again)
keeps them too.

### Other distributions

For other x86-64 distributions with glibc 2.39 or newer (checked on Debian
13, Ubuntu 24.04 and 26.04, and Fedora 45) there is an AppImage, a single
file that carries Tavern with its Qt and uses the machine's own C library,
drivers and sound:

```sh
bin/package-appimage           # build build/packaging/Tavern-<version>-x86_64.AppImage
bin/package-appimage --check   # and check it on clean Debian 13, Ubuntu 24.04 and 26.04, Fedora 45
```

It needs no root: the build runs inside a Debian 13 base image unpacked
under `build/packaging` (`--base ubuntu-26.04` for a newer Qt WebEngine on
glibc 2.43 or newer) and every tool is a pinned, checksummed download.
Run the file itself (`./Tavern-0.1.0-x86_64.AppImage`, or with a command:
`./Tavern-0.1.0-x86_64.AppImage status`). It installs no launcher entry by
itself. For logging in through the system browser, the login view's "Send
browser logins to Tavern" button writes the login's entry and D-Bus service
file with the image's path into your data folder, and offers to again when
the image has moved; `tavern login --remove-appimage-entry` removes them.
Logging in inside the window needs none of it. `packaging/README.md` has
how it is built, which systems it runs on and what the check cannot show.

An AppImage does not update itself, so a Tavern started from one asks the
project's page on GitHub once a day, never in its first seconds and never
while it downloads or checks the game, whether a newer version is out. The
request names neither you nor your install. When there is one, the
main window shows a quiet line with "Get Tavern X.Y.Z", which opens the
release page in your browser, and "Not now", which hides it until the next
version. A failed check says nothing and is tried again a day later (then
less often). Settings, About: "Tell me when a new version of Tavern is out"
turns it off. A Tavern installed as a package never asks: the system's
package manager updates it. `tavern version --check` asks once, for any
install.

## Where Tavern keeps things

Everything Tavern downloads or writes for the game lives in one folder, the
Tavern folder, chosen in the window the first time Tavern opens (proposed:
`$XDG_DATA_HOME/tavern`, usually `~/.local/share/tavern`) or with
`tavern folder --set DIR`:

| In the Tavern folder | What |
| --- | --- |
| `hearthstone/` | the game |
| `.hearthstone.tavern-token` | the saved login, readable only by you; `hearthstone/token` is a link to it, so an update can neither bring back an old login nor lose a new one |
| `.hearthstone.tavern/` | only while an install runs: the next version being put together, and the lock that keeps two Tavern windows (or the game and an update) apart |
| `game-home/` | the game's own home: its settings, caches and logs |
| `store/` | the download store: between installs only the build's metadata |
| `.tavern-folder` | marks the folder as Tavern's |

The folder you choose is always the one that holds the game folder, never the
game folder itself, so nothing Tavern makes lands beside your choice. Tavern
checks the folder before it creates anything there and says plainly when it
cannot use it: too little room for the game (about 14 GB, the game plus the
download while it runs; it warns when only the download's share is missing
and lets you go on), no permission to write, your home folder itself or `/`,
a folder that holds your home, a folder inside the game or the store, a folder
with other files in it (a folder is taken as an earlier Tavern folder only on
Tavern's own marks: its marker, an install's state, the store's marker or the
saved login, not because it has a folder named `hearthstone`, `game-home` or
`store`), a path that leads through a link to somewhere else
(it shows the real place), or a disk that cannot hold hard links or symbolic
links (FAT and exFAT sticks), which updates and the login need. For a folder
with other files in it, your home folder itself, or a disk's own top folder,
Tavern offers a new folder inside it instead (`Tavern`, or `Tavern-2` and so
on when that name is taken), once that folder has passed the same checks:
the window as a button, the command line at the end of its refusal with the
exact command to run (`"suggestion"` in `--json`).

The Settings page moves the folder later (`tavern folder --move DIR` does the
same): on the same disk it is one rename; to another disk Tavern copies
everything into a private folder of its own beside the new place, with each
file's permissions, access lists and times, reads the copy back and compares
it, puts it under the new name, and only then switches over and removes from
the old folder exactly what was copied, and only while it is unchanged: a file
that changed or appeared after the check stays there and is named. The old
folder stays complete until the copy is in use, and a Tavern stopped at any
moment finishes or undoes the move the next time it starts. Each rename is
flushed to the disk before the settings name the new place. When one side of
a stopped move cannot be reached (a disk that is not connected, an empty
mount point in its place), Tavern changes nothing there and keeps the record
of the move: every start says what waits and where (`tavern folder`, a note
on every command, a notice in the window), the folder in use keeps working,
and no other move starts. Once the disk is back, the next start finishes the
job by itself; `tavern folder --forget-move` (or "Stop waiting" in the
window) drops the record instead and says what stays where, which may
include a copy of the saved login. Leaving an empty folder that was there
before, an undone move puts back that very folder.

When the folder the settings name is not there, or another folder has taken
its place (a disk mounted under another name, a folder moved by hand),
Tavern says so and installs nothing into the empty place. `tavern folder
--set DIR` (the window's "Find it") takes the folder back from DIR only when
DIR is the folder Tavern chose (its `.tavern-folder` carries the same id);
`--set DIR --replace` (the window's "Start over") uses another folder
instead, and a game that is not in it is downloaded again.
Your own files and folders in the Tavern folder stay where they are: Tavern
moves only its own entries (the game, the installer's side folder, the saved
login, the game's home, the store and its marker), says in one sentence what
stays before the move and again after it (`"kept"` in `--json`), and never
opens, follows or changes anything else there. On the same disk each of its
entries is renamed into a hidden folder beside the new place, which then
takes the new name; to another disk only its entries are copied, checked and
removed. The old folder then stays with your entries in it, and is no longer
a Tavern folder. A stopped move of this kind is put right by the next start
like any other.
A move refuses a link or a mounted disk inside Tavern's own entries, and a
settings file kept inside the folder. The game is never
downloaded again for a move, and it cannot run during one. A window started
with `--folder DIR` shows that folder for the one run and does not move it.

An install from before the Tavern folder (the game in
`~/.local/share/tavern/hearthstone`, the store in `~/.cache/tavern/store`) is
found on the first run and kept where it is; its store moves into the folder.
A settings file that names separate places keeps working: if they make up one
folder's layout, that folder is taken as the Tavern folder (other files in it
stay where they are and are named, as long as the folder holds an install,
the store or the saved login), otherwise the three places are used as they
are.

Outside the Tavern folder there are only:

| What | Where | Option |
| --- | --- | --- |
| Settings, and which folder is the Tavern folder | `$XDG_CONFIG_HOME/tavern/settings.json` | `--settings` |
| The login's field names, written once after the first login in the window (never the token) | `$XDG_STATE_HOME/tavern/login-callback-shape.json` | |
| When an AppImage last looked for a newer Tavern, what it found, and the version "Not now" was pressed for | `$XDG_STATE_HOME/tavern/release-check.json` | |
| Stand-in libraries | `stubs/` next to the program: `build/stubs` in the checkout, `/usr/lib/tavern/stubs` when installed | `--stand-ins` |

Each place in the folder can still be named on its own (`--game-dir`,
`--home`, `--store`, and for `tavern open` too), which tests and test
installs use; `--folder DIR` uses another Tavern folder for one run.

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

## Logging in

The window's Log in button shows Blizzard's own login page inside Tavern.
"Log in with the system browser" opens the same page in your browser
instead; when you finish there, the browser hands the address it comes back
with to Tavern's login entry, `local.tavern.Login.desktop`, which passes it
to the waiting window. A launcher that supports D-Bus activation (GIO, which
GTK programs use, does) sends the address inside a D-Bus message to
`tavern login --dbus-activated`, started by the session bus from
`local.tavern.Login.service`, so it never appears in Tavern's command line.
Any other launcher runs `tavern login --callback ADDRESS`, which clears the
address from its command line as the first thing it does. A browser that
hands the address to `xdg-open` instead of opening it through GIO itself
still shows it in `xdg-open`'s own command line for a moment; Tavern cannot
change that.
Either way, an address is taken only while a window waits for one, only from
your own user, and only in the form a Battle.net login comes back in.

`tavern login --status` says whether a login is saved for the Tavern folder
in use and whether it can be read for you, without showing any of it: exit
status 0 when it is, 3 when no login is saved, and 4 when something is there
that the game would not read for you (saved under another user name, cut
short, not Tavern's, or a link in the game folder that leads elsewhere).
`--json` gives `{"state": "saved" | "none" | "damaged", "reason": ...,
"path": ...}`. The window's "logged in" uses the same check.

Upgrading from a version before the D-Bus entry: the package no longer
installs `tavern-login.desktop`, and the desktop's settings that named it
fall back to the new entry by themselves (both `xdg-mime query default` and
GIO pick the only installed handler of `blizzard-hearthstone://`). If
another program also handles those addresses, or a copy of the old entry
is left in `~/.local/share/applications`, the login view says so while it
waits for the browser; "Send browser logins to Tavern" fixes it, as does

```sh
xdg-mime default local.tavern.Login.desktop x-scheme-handler/blizzard-hearthstone x-scheme-handler/wtcg
```

## Layout

| Path | Contents |
| --- | --- |
| `bin/` | scripts: `build`, `test`, `check`, `fuzz`, `install`, `compare-install`, `reference-manifest`, `record-fixtures`, `watch-game-version` |
| `pkgbuild/` | the Arch package: `PKGBUILD` and `tavern.desktop` |
| `packaging/` | the AppImage for other distributions: pinned downloads, build and check scripts (`bin/package-appimage`) |
| `design/` | the icon set and the illustrations, drawn for Tavern |
| `tavern.pro` | top-level qmake project: the engine, the command line, the tests |
| `common.pri`, `.qmake.conf` | settings every project shares: C++20, warnings as errors, sanitizer switch |
| `mkspecs/features/` | qmake feature that passes Qt's headers as system headers |
| `src/engine/` | the headless engine, a static library: the byte reader, Blizzard's file formats, the install plan, the download store, the command line |
| `src/net/`, `src/fetch/`, `src/install/` | downloading, fetching a build's files, and installing, updating and verifying as one transaction |
| `src/unity/`, `src/game/`, `src/launch/` | the Unity player, the game's own files (login token, `client.config`, options, its home) and starting the game |
| `src/locations/` | the Tavern folder: where everything is, choosing and moving it |
| `src/app/`, `src/login/` | the window and the Battle.net login page, each a static library of its own |
| `src/cli/` | `main.cpp` of the `tavern` command, which only calls the libraries |
| `stubs/` | the generator and tests of the stand-in libraries (`stubs/README.md`) |
| `tests/<area>/` | Qt Test binaries, `tst_<area>`, linked against the libraries they test |
| `tests/synthetic/` | the synthetic builds of a made-up game the tests stand on, a static library; `tests/synthetictool/` writes them to disk (`tavern-synthetic-build`), `tests/generator/` tests them |
| `tests/fuzz/` | libFuzzer harnesses, built with clang by `bin/check` |
| `tests/workdir/` | `run`: every script and test program refuses to empty a directory that is not its own |
| `tools/` | helpers of the scripts: `workdir.py` and `workdir.sh` (the work-directory check), the referee, the fake patch service |
| `reference/` | copy of a working install and the Unity player (not in git) |
| `build/` | everything the build writes (not in git), and the recordings of Blizzard's servers in `build/recordings/` |

The code departs from the flat `src/` of the Omarchy app layout in one way:
each area is a static library (the engine in `src/engine/`, the others beside
it) that the `tavern` command, the tests and the window all link. Everything Tavern does is an
engine command, so the window stays a thin client and the tests exercise
exactly the code the command line runs, without compiling the sources a
second time.

## Building and checking

Needs `qmake6` (Qt 6), `make` and `g++`; `clang++` with libFuzzer for the
fuzz stage of the gate.

```sh
bin/build                  # build into build/; the program is build/tavern
bin/test                   # build, run every Qt Test binary offscreen, smoke-run tavern without a display
bin/check                  # the gate: work directories, clean -Werror build, tests, the window's tests and screenshots, the referee, the stand-ins, the package, the kill test, the game files, tests under ASan+UBSan, 30 s of fuzzing split over every harness
tests/workdir/run          # only the work-directory stage: no script empties a directory that is not its own
FUZZ_SECONDS=300 bin/check # the same with a longer fuzz run
FUZZ_EACH=600 bin/fuzz     # only the fuzzers, every harness for 600 s (FUZZ_JOBS at once)
build/tavern --help        # the commands; each one takes --json
```

`bin/check` prints one line per stage and exits 0 only if every stage that
ran passed. Its first stage, `workdir`, needs no build: it runs
`tests/workdir/run`, which shows that every script and test program that
empties a directory (`bin/build --clean`, `TAVERN_CHECK_DIR`, the kill test,
`stubs/build --out`, ...) refuses one that is not its own work directory
(`tools/workdir.py`: a marker file, or a new or empty directory) and leaves it
untouched; give each concurrent run its own directory with
`TAVERN_CHECK_DIR=build/check-<name> bin/check`. A stage it cannot run (no
libFuzzer) is shown as `SKIP` with the reason. Full logs are in `build/check/logs/`, the fuzz corpus grows in
`build/fuzz-corpus/`, and inputs that crashed the fuzzer land in
`build/fuzz-crashes/`.

### Synthetic builds and recordings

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
what the generator writes (`tests/generator`): `tools/verify_fixture_formats.py`
measures every number the generator declares in a build's `expected.json`,
and `bin/record-fixtures`, recording the synthetic build from a local
server, writes the same files byte for byte. `tools/referee` compares the
engine with cascette-py on it.

```sh
build/tests/synthetictool/tavern-synthetic-build --out DIR   # write the builds as recordings
tools/fake_patch_service.py --fixture DIR/0.1.0.1001.1-eu    # and serve one like the patch service and CDN
```

Recordings of Blizzard's servers are not part of the repository. `bin/record-fixtures`
writes one into `build/recordings/<version>-<region>/` (`TAVERN_RECORDINGS`
names another place), and `bin/reference-manifest` writes the reference
install's file list beside them. With a recording present, every test that
holds for any build runs on it too, and the checks that hold the
hand-checked numbers of the recorded build `37.0.2.256589.255790-eu` run;
without one they skip with one line that says what they need, and
`bin/check` lists every skip under its summary.

### Stand-ins

The replacements for the Mac-only libraries live in `stubs/`
(`stubs/README.md`). The `stubs` stage of `bin/check` runs their own tests;
the game itself is started on them only when asked for, because it takes
longer and needs the game copy in `reference/game`, which is not in git:

```sh
GAME_TEST=1 bin/check      # the gate plus the gametest stage: the game started without a window on the stand-ins just built
stubs/build && stubs/game-test   # the same test on its own, on build/stubs
```

Without the game copy the stage shows `SKIP` and says so.
`bin/watch-game-version` runs the same test by itself whenever it sees a new
game version (`--game-test` runs it every time).

## Releases

A release is a tag `vX.Y.Z` and its page,
`https://github.com/VkareGit/tavern/releases/tag/vX.Y.Z`. That address and
the version are written in one place, `packaging/project.env`: the program
(`tavern version`, through `common.pri`), the Arch recipes, the AppImage's
name and the release scripts all read it there. What changed in each
release is in `CHANGELOG.md`.

```sh
bin/release 0.1.0 --dry-run   # try it: build every release file from HEAD into build/release/0.1.0
bin/release 0.1.0             # on a clean tree: check, build, and print the git commands that publish it
packaging/aur/generate        # write the AUR recipes from pkgbuild/PKGBUILD's shared part (bin/check checks them)
packaging/aur/clean-build     # build both AUR recipes in a clean Arch system and run namcap, no root needed
packaging/ci/try-gate         # run the check workflow's gate here, in a fresh Arch system
```

`bin/release` checks that the version, the changelog's section for it and
the tag agree, then builds into `build/release/<version>/` the source
archive exactly as `git archive` makes it from the tag, the AppImage
(`bin/package-appimage --commit`), `SHA256SUMS` and the release notes cut
from the changelog. It creates no tag and pushes nothing; it prints the
commands. Pushing the tag starts `.github/workflows/release.yml`, which
runs the same script on the tag and publishes the files; every push and
pull request runs the gate in `.github/workflows/check.yml`. Because the
source archive carries the tag's commit, the AUR recipe can name its
checksum only after the release exists: `packaging/aur/generate --release
VERSION --sha256 SUM` records it in a commit after the release.

## Scripts

```sh
bin/record-fixtures        # record what Blizzard's servers send for the current build, into build/recordings
bin/watch-game-version     # ask Blizzard for the current version; record a new one and run every parser and the plan on it
bin/reference-manifest     # list the reference install with sizes and MD5 sums, beside the recordings
```

`tools/systemd/` holds a user service and timer that run
`bin/watch-game-version` once a day (templates; nothing installs them), and
`tools/fake_patch_service.py` serves a recorded or synthetic build locally, optionally
under a new version name, to rehearse a game update without Blizzard
(`--file-index` also serves a loose-object index of the recorded loose
objects, written by the script, since Blizzard's is not recorded).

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
system's libraries. The game comes straight from Blizzard's servers; neither
the program nor the repository ships any of it. The repository holds no
file of the game and no bytes recorded from Blizzard's servers, in its
current tree or in its history. The offline tests run on synthetic
builds of a made-up game (`tests/synthetic`), and recordings of Blizzard's
servers stay on the machine that made them (`build/recordings`).

The repository does hold facts about the game, read from it or measured,
which Tavern needs to work with it: `tools/referee/recorded.json` (for 13
parts of one recorded build, the row counts, sizes and digests cascette-py
produced, so the referee can check that recording where it exists; numbers
and hashes, not the data), `stubs/imports/current.json` (the names and
signatures of the native functions the game's managed code calls, from
which the stand-ins are generated), `tools/game_options_keys.json` (names,
defaults and ranges of the options Tavern writes to the game's
`options.txt`) and constants in the code (the login file's cipher,
measured sizes). It also holds data for the offline tests that is not
Tavern's: `tests/unity/data/` keeps an answer of Unity's release API and the
first bytes and the table of contents of Unity's Linux player package.

