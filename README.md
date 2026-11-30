<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Tavern

Tavern installs, updates and starts Hearthstone on Linux, without the
Battle.net client and without Wine or Proton. It downloads the game from
Blizzard's servers, logs you in to Battle.net in its own window and starts
the game with a native Linux Unity player.

![Tavern's main window, ready to play](docs/screenshots/main.png)

**Status: version 0.1.0.** Installing, updating, logging in and playing
work. The in-game shop does not: it is closed, also for gold (see
[What Tavern is not](#what-tavern-is-not)). The Arch package has been used
on one machine, the author's. The AppImage has been started and checked on
clean Debian 13, Ubuntu 24.04, Ubuntu 26.04 and Fedora 45 systems without
a display or a GPU, so a real game session has not been seen on those
([packaging/README.md](packaging/README.md), "Which systems").

- [Install](#install)
- [First run](#first-run)
- [What Tavern is not](#what-tavern-is-not)
- [Privacy and security](#privacy-and-security)
- [How it works](#how-it-works)
- Further down, for reference: [commands](#commands),
  [where Tavern keeps things](#where-tavern-keeps-things),
  [logging in](#logging-in), [packages](#packages), [layout](#layout),
  [building and checking](#building-and-checking),
  [releases](#releases), [licence](#licence)

## Install

Tavern runs on x86-64 Linux.

### Arch Linux: AUR (once published)

Two recipes, `tavern` (the latest release) and `tavern-git` (the newest
commit), built from `packaging/aur`. With an AUR helper:

```sh
yay -S tavern
```

### Other distributions: AppImage

Each release on the repository's Releases page has
`Tavern-<version>-x86_64.AppImage`, a single file that carries Tavern and
its Qt, and `SHA256SUMS`:

```sh
sha256sum -c --ignore-missing SHA256SUMS
chmod +x Tavern-0.1.0-x86_64.AppImage
./Tavern-0.1.0-x86_64.AppImage                 # the window
./Tavern-0.1.0-x86_64.AppImage status          # any command, without a display
```

It needs from the system: glibc 2.39 or newer and a C++ library from GCC 13
or newer (Debian 13, Ubuntu 24.04 and anything newer), a graphics driver
with OpenGL, the libraries every desktop has (X11 or Wayland client
libraries, fontconfig, freetype, ALSA), and FUSE to mount itself, or
`--appimage-extract-and-run` without it. It installs no launcher entry by
itself; see [Packages](#packages) for that and for its once-a-day look for
a newer version.

### From source

On Arch or Omarchy:

```sh
git clone https://github.com/VkareGit/tavern.git
cd tavern
bin/install                # build the package, check it, install it with pacman
```

`bin/install` builds `tavern-<version>-1-x86_64.pkg.tar.zst` with
`makepkg`, checks what is in it, and runs `sudo pacman -U` on it: that is
the one place it asks for your password. `bin/install --no-install` stops
before pacman.

Elsewhere, `bin/build` builds into `build/`; the program is `build/tavern`
and its stand-in libraries are `build/stubs`. Building needs:

- Qt 6.8 or newer: Base, Declarative, Wayland and WebEngine, with `qmake6`
  (built and tested with Qt 6.8.2 on Debian 13, 6.10.2 on Ubuntu 26.04
  and 6.12 on Arch);
- a C++20 compiler and `make` (GCC 14 is the oldest that has built it);
- OpenSSL's libcrypto and zlib;
- Python 3.11 or newer and a C compiler, for the stand-in libraries.

## First run

1. **Choose the Tavern folder.** The first window asks where Tavern keeps
   the game; `~/.local/share/tavern` is proposed. The game takes about
   13.2 GB once installed, and the first install needs about 0.8 GB more
   while it downloads (the files in flight and Unity's 81 MB player
   package), so about 14 GB free on that disk. Tavern says plainly when a
   folder will not do (too little room, no permission to write, your home
   folder itself, a folder full of other files) and offers a folder inside
   it instead.

   ![The first run: choosing the Tavern folder](docs/screenshots/first-run.png)

2. **Install.** Tavern downloads the game and shows how far it is. It can be
   stopped at any moment: the next start goes on where it stopped.

   ![Installing, with progress](docs/screenshots/installing.png)

3. **Log in.** "Log in" shows Battle.net's own login page inside the window
   (below, the tests' stand-in page); "Log in with the system browser"
   opens it in your browser instead. You can log in while the download
   runs. You need your own Battle.net account.

   ![Logging in](docs/screenshots/login.png)

4. **Play.** Tavern checks once more that the game is complete and current,
   then starts it. Settings hold the region, the game's language, its
   display, graphics and sound options, a command to start the game through
   (for example `gamescope`), and a button that opens the Battle.net shop.

   ![Settings](docs/screenshots/settings.png)

## What Tavern is not

- It is not affiliated with Blizzard Entertainment. Hearthstone and
  Battle.net are trademarks of Blizzard Entertainment, Inc.; this project
  is not endorsed by Blizzard.
- It ships no game files. The game is downloaded from Blizzard's servers by
  your own machine, and neither the program nor this repository contains
  any of it.
- It needs your own Battle.net account; it does not get around a login or
  a purchase.
- The in-game shop is closed in Tavern, also for purchases with gold,
  because the game's shop needs Blizzard's macOS-only commerce library;
  what you buy in the Battle.net shop, on a phone or on Windows shows up in
  the game.
- Blizzard has not authorised Tavern. Using a third-party launcher is at
  your own risk under Blizzard's terms of use.

## Privacy and security

**The saved login.** After you log in, Tavern keeps only the login token
Battle.net hands back, in `.hearthstone.tavern-token` in the Tavern folder,
a file only your user can read (mode 0600). It is encrypted the way the game
expects to read it, with a key made from your user name and a constant in
the game: that keeps it from being read at a glance, not from anyone who can
read your files. Treat it like a password. "Log out" (or `tavern logout`)
deletes it. The login page runs in a private session that keeps nothing on
disk, and Tavern's code sees only the addresses the page goes to, never
what you type.

**What Tavern contacts.**

- Blizzard's version service (`https://<region>.version.battle.net`), over
  HTTPS, to learn which build is current, and Blizzard's download servers
  (CDN) for the game's files. The files come over plain HTTP, as Blizzard
  serves them; each is checked before it is used against Blizzard's
  checksums, which follow from what the version service sent over HTTPS.
- Unity's release API (`https://services.api.unity.com`) and the download
  address it names (`download.unity3d.com`), for the Linux player, only
  when the game needs a Unity version Tavern has not installed yet.
- Battle.net's login page and the sign-in providers it offers (Google,
  Apple and others), only while you log in.
- GitHub's API, only from an AppImage: at most once a day, to ask whether a
  newer Tavern is out. The request carries no cookie and no login, and
  names neither you nor your install, only Tavern's version. Settings, About, "Tell me when a new version
  of Tavern is out" turns it off. A Tavern that is not started from an
  AppImage never asks.

Nothing else is sent. Addresses such as the Battle.net shop or a release
page open in your browser only when you press their button. The game
itself, once started, talks to Blizzard as it does on any other system;
the stand-in libraries answer its questions as the macOS ones would (for
example free disk space and memory, which the game reports to Blizzard).

## How it works

Blizzard publishes Hearthstone for macOS as a Unity game whose program is
the same on every platform. Tavern installs the macOS build's data, adds the
Linux Unity player of exactly the version the game was built with, and puts
small generated libraries where the game expects macOS ones.

1. Tavern asks Blizzard which build is current for your region and reads
   that build's file list. Out of the 47 000 entries it picks the ones a
   desktop install in your language needs.
2. Each file is downloaded, decoded and compared with the checksum Blizzard
   publishes for it. Nothing is placed in the game folder until it matches.
   An install or update is one transaction: the new version is put together
   beside the old one and swapped in with a single rename, so an
   interrupted update leaves the previous version playable.
3. The game's files say which Unity version they need. Tavern gets the
   matching Linux player from Unity's own download service (an 81 MB
   package) and checks it the same way.
4. The game calls a handful of libraries that only exist on a Mac. Tavern
   generates stand-ins for them from the list of functions the game
   actually calls (`stubs/`), and regenerates them when that list changes.
5. Logging in happens on Battle.net's page inside the window. Tavern keeps
   only the token Battle.net hands back, stored the way the game reads it.
6. Play checks once more that the install is sound and current, then starts
   the game in its own home folder so it does not write into yours.

The sections below are reference: every command, where each file lives,
how the packages are built, and how the project is checked and released.

## Commands

`tavern` alone opens the window; every other command runs without a
display, and each takes `--json`.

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
tavern self-status          # how this Tavern is installed (package, installed from the AppImage, or a file)
tavern self-install         # from an AppImage: install it on this computer, or update the installed copy
tavern self-uninstall [--remove-game]  # remove the Tavern installed from an AppImage (keeps the game by default)
tavern help                 # every command with its options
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

## Where Tavern keeps things

Everything Tavern downloads or writes for the game lives in one folder, the
Tavern folder, chosen in the window the first time Tavern opens (proposed:
`~/Games/Tavern`, or `~/Games/Tavern-2` and so on when that name already
holds something else) or with `tavern folder --set DIR`:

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
| A Tavern installed from its AppImage (`tavern self-install`): the copy, and the record of every file it wrote | `~/.local/lib/tavern/Tavern.AppImage`, `$XDG_STATE_HOME/tavern/self-install.json` | |
| Stand-in libraries | `stubs/` next to the program: `build/stubs` in the checkout, `/usr/lib/tavern/stubs` when installed | `--stand-ins` |

Each place in the folder can still be named on its own (`--game-dir`,
`--home`, `--store`, and for `tavern open` too), which tests and test
installs use; `--folder DIR` uses another Tavern folder for one run.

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

## Packages

### The Arch package

`bin/install` builds `tavern-<version>-1-x86_64.pkg.tar.zst` with `makepkg`
(about a minute), lists what is in it, runs the unpacked program without a display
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
symbols. It leaves everything that is yours, listed in
[Where Tavern keeps things](#where-tavern-keeps-things): the
Tavern folder you chose on the first run (`~/Games/Tavern` unless you
chose another; `tavern folder` prints it), which holds the game, its own
home, the saved login and the download store; the small settings file in
`~/.config/tavern`; and, if you logged in through the window, the record of
the login's field names in `~/.local/state/tavern`. Delete the Tavern folder
and those two directories by hand to remove Tavern completely (the folder
holds many gigabytes and the login token). An upgrade (`bin/install` again)
keeps them too.

### The AppImage

For other x86-64 distributions with glibc 2.39 or newer (started and
checked without a display on clean Debian 13, Ubuntu 24.04 and 26.04, and
Fedora 45) there is an AppImage, a single file that carries Tavern with its
Qt and uses the machine's own C library, drivers and sound. To build one:

```sh
bin/package-appimage           # build build/packaging/Tavern-<version>-x86_64.AppImage
bin/package-appimage --check   # and check it on clean Debian 13, Ubuntu 24.04 and 26.04, Fedora 45
```

It needs no root: the build runs inside a Debian 13 base image unpacked
under `build/packaging` (`--base ubuntu-26.04` for a newer Qt WebEngine on
glibc 2.43 or newer) and every tool is a pinned, checksummed download.
Run the file itself (`./Tavern-0.1.0-x86_64.AppImage`, or with a command:
`./Tavern-0.1.0-x86_64.AppImage status`). On its first run the window offers
**Install Tavern on this computer** before the folder choice, or **Just run
it this time** to use the file as it is. Installing (`tavern self-install`
does the same from a terminal) needs no root and writes only into your home:

| What | Where |
| --- | --- |
| A copy of the image (the downloaded file can be deleted afterwards) | `~/.local/lib/tavern/Tavern.AppImage` |
| The applications menu entry and its icons, taken from the image | `$XDG_DATA_HOME/applications/tavern.desktop`, `$XDG_DATA_HOME/icons/hicolor/*/apps/tavern.*` |
| The browser login's entry and D-Bus service file, naming the copy | `$XDG_DATA_HOME/applications/local.tavern.Login.desktop`, `$XDG_DATA_HOME/dbus-1/services/local.tavern.Login.service` |
| A `tavern` command, only when `~/.local/bin` exists and holds no `tavern` | `~/.local/bin/tavern` (a link to the copy) |
| The record of all of the above | `$XDG_STATE_HOME/tavern/self-install.json` |

A file of someone else's at any of those names is never replaced; the
result names it. Running a newer downloaded file later offers **Update the
installed Tavern to X.Y.Z** (at the first run in the same step, otherwise as a
line at the foot of the main page); an older file never replaces a newer
copy unless `tavern self-install --force` asks it to. Settings, About, This
Tavern says how this Tavern is installed and has **Remove Tavern from this
computer…**, which asks whether to keep the game: `tavern self-uninstall`
removes exactly the files the record lists and only while each is still as
written (anything changed by hand stays and is named);
`--remove-game` also removes the Tavern folder's own entries (your other
files in it stay) and Tavern's settings, state and cache. With Tavern from
your system's packages installed too, the installed copy's entries hide the
package's (same names, your data folder comes first), so the menu starts the
copy until it is removed; the package itself is never touched.

Without the self-install, logging in through the system browser still
works: the login view's "Send browser logins to Tavern" button writes the
login's entry and D-Bus service file with the image's path into your data
folder, and offers to again when the image has moved; `tavern login
--remove-appimage-entry` removes them. Logging in inside the window needs
none of it. `packaging/README.md` has how it is built, which systems it runs
on and what the check cannot show.

An AppImage does not update itself, so a Tavern started from one asks the
project's page on GitHub once a day, never in its first seconds and never
while it downloads or checks the game, whether a newer version is out. The
request names neither you nor your install. When there is one, the
main window shows a quiet line with "Get Tavern X.Y.Z", which opens the
release page in your browser (download the new file and run it: it offers
to update the installed copy), and "Not now", which hides it until the next
version. A failed check says nothing and is tried again a day later (then
less often). Settings, About: "Tell me when a new version of Tavern is out"
turns it off. A Tavern installed as a package never asks: the system's
package manager updates it. `tavern version --check` asks once, for any
install.

## Layout

| Path | Contents |
| --- | --- |
| `bin/` | scripts: `build`, `test`, `check`, `fuzz`, `install`, `package-appimage`, `release`, `readme-screenshots`, `compare-install`, `reference-manifest`, `record-fixtures`, `watch-game-version` |
| `pkgbuild/` | the Arch package: `PKGBUILD` and `tavern.desktop` |
| `packaging/` | the AppImage for other distributions: pinned downloads, build and check scripts (`bin/package-appimage`); the AUR recipes (`packaging/aur`); the version and the project's address (`packaging/project.env`) |
| `.github/workflows/` | the gate on every push and pull request, and the release of a tag |
| `docs/screenshots/` | the README's pictures, made by `bin/readme-screenshots` |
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
| `build/` | everything the build writes (not in git), and the recordings of Blizzard's and Unity's servers in `build/recordings/` |

The code departs from the flat `src/` of the Omarchy app layout in one way:
each area is a static library (the engine in `src/engine/`, the others beside
it) that the `tavern` command, the tests and the window all link. Everything Tavern does is an
engine command, so the window stays a thin client and the tests exercise
exactly the code the command line runs, without compiling the sources a
second time.

## Building and checking

Needs what [From source](#from-source) lists; `clang++` with libFuzzer for
the fuzz stage of the gate.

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
`bin/check` lists every skip under its summary. Unity's excerpts (its
release API's answer and the first bytes, table of contents and payload
head of the player package for 6000.3.11f1) are recorded the same way, by
`tests/unity/record-excerpts` into `build/recordings/unity/`; the Unity
tests and fuzz seeds otherwise run on packages generated in the same shape
(`tests/unity/testpackages.h`).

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

A release is a tag `vX.Y.Z` and its page, `<address>/releases/tag/vX.Y.Z`
under the repository's address. That address and the version are written
in one place, `packaging/project.env`: the program
(`tavern version`, through `common.pri`), the Arch recipes, the AppImage's
name and the release scripts all read it there. What changed in each
release is in `CHANGELOG.md`.

```sh
bin/release 0.1.0 --dry-run   # try it: build every release file from HEAD into build/release/0.1.0
bin/release 0.1.0             # on a clean tree: check, build, and print the git commands that publish it
packaging/aur/archive-sum 0.1.0  # after the tag is published: the SHA-256 of GitHub's source archive for the AUR recipe
packaging/aur/generate        # write the AUR recipes from pkgbuild/PKGBUILD's shared part (bin/check checks them)
packaging/aur/clean-build     # build both AUR recipes in a clean Arch system and run namcap, no root needed
packaging/ci/try-gate         # run the check workflow's gate here, in a fresh Arch system
```

`bin/release` checks that the version, the changelog's section for it and
the tag agree, then builds into `build/release/<version>/` what a person
downloads, installers and no archive to unpack:

| File | What |
| --- | --- |
| `Tavern-<version>-x86_64.AppImage` | `bin/package-appimage --commit`; run, it offers to install itself |
| `tavern-<version>-1-x86_64.pkg.tar.zst` | the Arch package (`sudo pacman -U` it), the AUR recipe built from the commit in a clean Arch system without root (`packaging/aur/clean-build --commit`) |
| `SHA256SUMS` | the two files' SHA-256 |
| `release-notes.md` | a "How to install" block, then the version's section of the changelog |

There is no source archive among them: GitHub adds its own "Source code"
links to every release. It creates no tag and pushes nothing; it prints the
commands. Pushing the tag starts `.github/workflows/release.yml`, which
runs the same script on the tag and publishes the files; every push and
pull request runs the gate in `.github/workflows/check.yml`. The AUR recipe
builds from GitHub's "Source code (tar.gz)" of the tag; because it carries
the tag's commit, its checksum exists only after the release:
`packaging/aur/archive-sum VERSION` downloads it, checks that it holds
exactly what `git archive` gives for the tag here and prints the SHA-256,
and `packaging/aur/generate --release VERSION --sha256 SUM` records it in a
commit after the release.

## Scripts

```sh
bin/record-fixtures        # record what Blizzard's servers send for the current build, into build/recordings
bin/watch-game-version     # ask Blizzard for the current version; record a new one and run every parser and the plan on it
bin/reference-manifest     # list the reference install with sizes and MD5 sums, beside the recordings
bin/readme-screenshots     # make docs/screenshots/ again from the window's tests (English, default accent, made-up data)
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
file of the game and no bytes recorded from Blizzard's or Unity's servers,
in its current tree or in its history. The offline tests run on synthetic
builds of a made-up game (`tests/synthetic`) and generated Unity packages
(`tests/unity`), and recordings of either server stay on the machine that
made them (`build/recordings`).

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

