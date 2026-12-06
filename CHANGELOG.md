<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Changelog

Every release of Tavern and what it brings. The form follows
[Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/) and the
numbers follow [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html).
`bin/release` takes a release's notes from its section here, so a release
cannot be made before its section exists.

## Unreleased

## 0.1.4 - 2026-12-06

### Added

- **Check for Tavern updates** in Settings, About asks right away whether
  a newer Tavern is out, also when the once-a-day check is switched off,
  and says in one sentence what it found: a new version with its number,
  that you have the newest Tavern, or that the check did not work. A new
  version shows with the same notice and **Update Tavern** button as
  before (on Arch, the button that opens the release page); nothing is
  downloaded until you press it. The answer counts as the day's check, and
  a second press within a minute shows it again without asking. The same
  from a terminal: `tavern self-check`.
- When Battle.net did not accept the saved login, the window says so in
  one sentence after the game closes and offers **Log in again**, with
  **Play anyway** beside it. Tavern reads only whether the game's login
  log has the game's own lines for it, never copies any of it, and never
  deletes the login; a new login, or a game that logs in, takes the notice
  away. The same from a terminal: `tavern status --json` (`loginRefused`).
- Settings, Game logs: **Detailed network log** (off by default) makes the
  game write how it loses and finds a match again, to help find out why a
  match did not resume. A logging setup of the game's own is left as it
  is. After every game Tavern keeps a copy of the game's log; the last
  five stay, and **Open folder** shows them. The same from a terminal:
  `tavern net-log --on`.

## 0.1.3 - 2026-12-01

Updating to 0.1.3 itself is still done the old way: download the new
AppImage and run it, or install the new package. From 0.1.3 on, later
versions arrive through the button.

### Added

- Tavern updates itself. When a newer version is out, the notice on the
  main page and Settings, About offer **Update Tavern**: Tavern downloads
  the new AppImage from its GitHub release, checks it against the
  release's SHA-256 sums, lets it install itself and restarts into it.
  The window shows how much is downloaded and how fast, and Cancel leaves
  the running version as it was. The same from a terminal:
  `tavern self-update`.
- Run from a downloaded AppImage that is not installed, the update saves
  the new file next to the old one and opens it; the old file stays.
- A Tavern installed as an Arch package now looks for new versions too
  (the same once-a-day check, which Settings can turn off) and says to
  install the new package; it never replaces itself.

### Changed

- Tavern does not update itself while the game runs or is being installed
  or checked, and the game waits while Tavern updates.

## 0.1.2 - 2026-12-01

### Changed

- A game update that adds a native function the stand-ins do not have no
  longer needs a new Tavern. The install gives such a function a default
  answer (0, nothing, false or 0.0, by what it returns), and the update and
  the game go on. The install's output and `tavern launch --check` list
  these functions, and the game's log names one the first time it is
  called.
- When a game version truly needs a newer Tavern, the window says so in one
  sentence and offers a button that opens the releases page. The window no
  longer shows commands meant for developers.

### Fixed

- The age-signals request that Hearthstone 37.2 added (used by its mobile
  login) now hears at once that the platform does not support it, instead
  of never hearing back.

## 0.1.1 - 2026-12-01

### Fixed

- Hearthstone 37.2, released on 2026-12-01, could not be installed or
  updated: Tavern said "This game version is not supported yet". The
  stand-ins for the game's macOS-only libraries now cover that version.

## 0.1.0 - 2026-11-30

The first release.

### Added

- Installs Hearthstone on Linux straight from Blizzard's servers, without
  the Battle.net client and without a Windows compatibility layer: it reads
  Blizzard's version service, the game's file tables and its content
  archives, and checks every file against Blizzard's own checksums.
- Updates download only the files that changed. An install or update is
  one transaction: stopped at any moment, the game folder holds either the
  previous or the new build, and the next run goes on from where it
  stopped.
- `tavern verify` (and `--deep`) finds damaged or missing files and repairs
  them, with progress while files are checked.
- Downloads that go silent or trickle are dropped and tried on another
  server, broken downloads resume from the byte they reached, and Ctrl+C
  stops cleanly.
- Starts the game with the Unity player for the game's version, installed
  from Unity's small package, and with stand-ins for the macOS libraries the
  game expects; the installed game is checked before every start.
- A window built around a few large buttons and a drawn tavern
  illustration: install, update, play and log in, with a progress card, a
  settings page for the game's own options (full screen, resolution,
  volumes, game language), in English and Polish, following the desktop's
  theme and language live.
- Logging in to Battle.net inside the window, or through the system
  browser, which hands the login back to Tavern; `tavern login --status`
  and `tavern logout`.
- On the first run Tavern asks where its folder goes; `tavern folder
  --move` moves it later without downloading the game again, removing only
  what it created and verified, and nothing Tavern creates lands outside
  the chosen folder.
- Every action works from the command line without a display, with
  `--json` output for scripts (`tavern help` lists them).
- An Arch Linux package with a launcher entry and an icon, and an AppImage
  for other x86-64 distributions with glibc 2.39 or newer. Tested on Arch
  Linux, Debian 13, Ubuntu 24.04, Ubuntu 26.04 and Fedora 45.
- The settings page says that the in-game shop is closed and has a button
  that opens the Battle.net shop in the browser.
- The AppImage installs itself: on its first run it offers "Install Tavern
  on this computer" (or "Just run it this time"), which puts a copy in
  `~/.local/lib/tavern`, an entry with its icon in the applications menu,
  the browser login's entry and a `tavern` command in `~/.local/bin`, all in
  your home and without root. A newer downloaded file offers to update the
  installed copy, and Settings can remove Tavern again, keeping the game or
  not. The same from a terminal: `tavern self-install`, `tavern
  self-uninstall` and `tavern self-status`.
- A release's files are the AppImage, the Arch package for `pacman -U`
  and their checksums, with how to install them at the top of the notes.

### Known limitations

- The in-game shop is closed, also for purchases with gold: the game's shop
  needs Blizzard's commerce library, which exists only for macOS. What you
  buy in the Battle.net shop, on a phone or on Windows shows up in the game.
