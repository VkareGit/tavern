<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# How Tavern works

For anyone curious how Hearthstone runs on Linux without the Battle.net app
and without Wine, and what Tavern does at each step.

## The idea

Blizzard publishes Hearthstone for macOS as a Unity game whose program is
the same on every platform. Tavern installs the macOS build's data, adds the
Linux Unity player of exactly the version the game was built with, and puts
small generated libraries where the game expects macOS ones. Every file
that comes from Blizzard stays exactly as Blizzard publishes it.

## Step by step

1. **Which build.** Tavern asks Blizzard's version service which build is
   current for your region and reads that build's file list. Out of its
   47 000 entries it picks the ones a desktop install in your language
   needs.
2. **Downloading.** Each file is downloaded from Blizzard's servers,
   decoded and compared with the checksum Blizzard publishes for it.
   Nothing is placed in the game folder until it matches.
3. **One transaction.** An install or update is put together beside the
   old version and swapped in with a single rename, so an interrupted
   update leaves the previous version playable, and the next run goes on
   from where it stopped. Updates download only the files that changed.
4. **The Linux player.** The game's files say which Unity version they
   need. Tavern gets the matching Linux player from Unity's own download
   service (an 81 MB package) and checks it the same way.
5. **The stand-ins.** The game calls a handful of libraries that only exist
   on a Mac (macOS frameworks and the plug-ins of `Hearthstone.app`).
   Tavern brings a small Linux library for each, generated from the list
   of functions the game calls. A line in Mono's configuration sends each
   name to its stand-in; no Blizzard file is changed for it. When a game
   update calls a function these libraries do not have yet, the install
   gives that function a default answer (0, nothing or false) through a
   line of its own, so the update and the game go on without a new Tavern;
   the next release generates the libraries from the new list.
   [stubs/README.md](../stubs/README.md) has the details.
6. **The game's settings.** Tavern writes the small files the game reads
   for its connection, language and options (`client.config` and
   `options.txt`), from the region, language and settings you chose.
7. **Logging in** happens on Battle.net's page inside the window. Tavern
   keeps only the token Battle.net hands back, stored the way the game
   reads it ([login.md](login.md)).
8. **Play** checks once more that the install is sound and current, then
   starts the game in its own home folder (`game-home/` in the Tavern
   folder), so it does not write into yours.

**Check files** (`tavern verify`) runs step 2 over the installed game: a
file whose size and time are unchanged since it was checked is trusted, any
other is read and compared with Blizzard's checksum (`--deep` reads every
file), and what is damaged or missing is downloaded again.

## The installer of the AppImage

The AppImage is one file that carries Tavern with its Qt and uses the
machine's own C library, graphics drivers and sound. On its first run the
window offers **Install Tavern on this computer** before the folder choice,
or **Just run it this time** to use the file as it is. Installing (`tavern
self-install` does the same from a terminal) needs no root and writes only
into your home: a copy of the image, the applications menu entry and its
icons, the browser login's entry, a `tavern` command when `~/.local/bin`
exists, and a record of all of it. Removing it removes exactly what that
record lists. [packaging.md](packaging.md#the-appimage) lists the files.

## How the code is laid out

Everything Tavern does is a command of a headless engine; the window only
calls it, so the tests exercise exactly the code the command line runs.
[building.md](building.md#layout) lists the directories.
