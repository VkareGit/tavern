<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Packages and releases

For anyone who installs Tavern from a package, builds the packages, or makes
a release. How the AppImage is built, which systems it was checked on and
what that check cannot show is in [packaging/README.md](../packaging/README.md).

There are two ways to install Tavern, both attached to every release on the
[Releases page](https://github.com/VkareGit/tavern/releases): the AppImage
for any x86-64 distribution, and the Arch package. The AUR is not used yet
([below](#the-aur-recipes-kept-for-later)).

## The Arch package

From a release, install the package file with pacman, which also brings in
what it depends on:

```sh
sudo pacman -U tavern-0.1.3-1-x86_64.pkg.tar.zst
```

From a checkout, `bin/install` builds `tavern-<version>-1-x86_64.pkg.tar.zst`
with `makepkg` (about a minute), lists what is in it, runs the unpacked
program without a display (`tavern version`, `tavern help`, `tavern status
--offline`), validates the desktop entry, and then runs `sudo pacman -U` on
the package and its `-debug` package: that is the one place it asks for your
password (and `makepkg -s` asks too if a dependency is missing). Everything
it writes stays in `build/makepkg/`. Run it again after any change; the new
package replaces the old one. `bin/install --no-install` stops before
pacman and needs no password.

Then start Tavern from the app launcher or run `tavern` in a terminal. The
package installs:

| Path | What |
| --- | --- |
| `/usr/bin/tavern` | a link to `/usr/lib/tavern/tavern` |
| `/usr/lib/tavern/tavern` | the program |
| `/usr/lib/tavern/libtavern-login.so` | the login page's part of the program, loaded only when the window logs in |
| `/usr/lib/tavern/stubs/` | the stand-in libraries, built when the package is |
| `/usr/share/applications/tavern.desktop` | the launcher entry |
| `/usr/share/applications/local.tavern.Login.desktop` | the entry that hands a login finished in the browser back to Tavern ([login.md](login.md)) |
| `/usr/share/dbus-1/services/local.tavern.Login.service` | the same through D-Bus activation |
| `/usr/share/icons/hicolor/*/apps/tavern*` | the icon and its symbolic form (`design/icon`) |
| `/usr/share/licenses/tavern/LICENSE` | the licence |

`sudo pacman -R tavern` removes only those files; [files.md](files.md#removing-everything)
lists what stays and how to remove it. A Tavern installed as a package
looks for a newer Tavern once a day, as the AppImage does (below), but never
replaces itself: that needs the administrator's password, which Tavern does
not ask for. When there is one, the window says to install the new package
and its button opens the release page; a new release's package file,
installed the same way, updates it. `tavern self-update` says the same in a
terminal (exit status 3), and `tavern version --check` asks once. Settings,
About, **Check for Tavern updates** asks right away, and with a new version
out its button leads to the release page as well.

## The AppImage

For other x86-64 distributions with glibc 2.39 or newer there is an
AppImage, `Tavern-<version>-x86_64.AppImage`: a single file that carries
Tavern with its Qt and uses the machine's own C library, graphics drivers
and sound. It needs, besides glibc, a C++ library from GCC 13 or newer
(Debian 13, Ubuntu 24.04 and anything newer), a graphics driver with
OpenGL, the libraries every desktop has (X11 or Wayland client libraries,
fontconfig, freetype, ALSA), and FUSE to mount itself, or
`--appimage-extract-and-run` without it.

```sh
sha256sum -c --ignore-missing SHA256SUMS       # optional: the file is the one released
chmod +x Tavern-0.1.3-x86_64.AppImage
./Tavern-0.1.3-x86_64.AppImage                 # the window
./Tavern-0.1.3-x86_64.AppImage status          # any command, without a display
```

On its first run the window offers **Install Tavern on this computer**
before the folder choice, or **Just run it this time** to use the file as
it is. Installing (`tavern self-install` does the same from a terminal)
needs no root and writes only into your home:

| What | Where |
| --- | --- |
| A copy of the image (the downloaded file can be deleted afterwards) | `~/.local/lib/tavern/Tavern.AppImage` |
| The applications menu entry and its icons, taken from the image | `$XDG_DATA_HOME/applications/tavern.desktop`, `$XDG_DATA_HOME/icons/hicolor/*/apps/tavern.*` |
| The browser login's entry and D-Bus service file, naming the copy | `$XDG_DATA_HOME/applications/local.tavern.Login.desktop`, `$XDG_DATA_HOME/dbus-1/services/local.tavern.Login.service` |
| A `tavern` command, only when `~/.local/bin` exists and holds no `tavern` | `~/.local/bin/tavern` (a link to the copy) |
| The record of all of the above | `$XDG_STATE_HOME/tavern/self-install.json` |

A file of someone else's at any of those names is never replaced; the
result names it. Running a newer downloaded file later offers **Update the
installed Tavern to X.Y.Z** (at the first run in the same step, otherwise as
a line at the foot of the main page); an older file never replaces a newer
copy unless `tavern self-install --force` asks it to. Settings, About, This
Tavern says how this Tavern is installed and has **Remove Tavern from this
computer…**, which asks whether to keep the game: `tavern self-uninstall`
removes exactly the files the record lists and only while each is still as
written (anything changed by hand stays and is named); `--remove-game` also
removes the Tavern folder's own entries (your other files in it stay) and
Tavern's settings, state and cache. With Tavern from your system's packages
installed too, the installed copy's entries hide the package's (same names,
your data folder comes first), so the menu starts the copy until it is
removed; the package itself is never touched.

Without the self-install, logging in through the system browser still
works: the login view's **Send browser logins to Tavern** button writes the
login's entry and D-Bus service file with the image's path into your data
folder ([login.md](login.md)).

A Tavern started from an AppImage asks the project's page on GitHub once a
day, never in its first seconds and never while it downloads or checks the
game, whether a newer version is out. The request names neither you nor
your install. When there is one, the main window shows a quiet line with
**Update Tavern to X.Y.Z** and **Not now**, which hides it until the next
version; Settings, About has the same button. A failed check says nothing
and is tried again a day later (then less often). Settings, About, "Tell
me when a new version of Tavern is out" turns it off. **Check for Tavern
updates** below it asks right away, also while the switch is off, and says
in one sentence whether a new version is out, this one is the newest, or
the check did not work; a newer version then shows with its **Update
Tavern** button as above, and nothing is downloaded until that is pressed.
Its good answer counts as the day's check, and a second press within a
minute shows the same answer without asking again (`tavern self-check` in
a terminal).

**Update Tavern** (or `tavern self-update` in a terminal) does this, and
waits while the game runs or is being installed or checked:

1. It asks GitHub's API for the latest release and takes it only when it is
   newer than this Tavern (and than the installed copy): never an older or
   the same version, never a draft or a pre-release.
2. It downloads the release's `SHA256SUMS` and
   `Tavern-<version>-x86_64.AppImage` into
   `$XDG_CACHE_HOME/tavern/self-update`, the AppImage first as a `.part`
   file that nobody can run, from `<repository>/releases/download/v<version>/`
   and the storage host GitHub sends it to (HTTPS only, `github.com`,
   `api.github.com` and hosts below `githubusercontent.com`; a file the
   release names anywhere else is refused unread), each of exactly the size
   the release names and the AppImage at most 512 MiB.
3. It checks the AppImage's SHA-256 against the line for its exact name in
   `SHA256SUMS`, and that it starts like an AppImage. Only then does the
   file lose `.part` and become runnable; a mismatch, a missing line or a
   short file deletes it and changes nothing.
4. The installed copy: the new file installs itself (`self-install`), so a
   later version brings its own rules for where it goes, and the window
   restarts into it. A file run without installing ("Just run it this
   time"): the new file is saved next to it under its release name and
   opened from there; the old file stays, because Tavern never deletes a
   file you put somewhere yourself.

Cancel, Ctrl+C or a lost network stop it at any point before step 4 with
the running Tavern as it was and the partial file deleted; the next try
starts the download over. The game, the login, the settings and the Tavern
folder are never touched. The checksum comes from the same release as the
file, so it catches a damaged or swapped download, not a release published
by someone who controls the repository ([privacy.md](privacy.md)). Tavern
0.1.2 and older have no such button: download the new AppImage and run it
once, and it offers to update the installed copy.

To build one:

```sh
bin/package-appimage           # build build/packaging/Tavern-<version>-x86_64.AppImage
bin/package-appimage --check   # and check it on clean Debian 13, Ubuntu 24.04 and 26.04, Fedora 45
```

It needs no root: the build runs inside a Debian 13 base image unpacked
under `build/packaging` (`--base ubuntu-26.04` for a newer Qt WebEngine on
glibc 2.43 or newer) and every tool is a pinned, checksummed download.

## Releases

A release is a tag `vX.Y.Z` and its page, `<address>/releases/tag/vX.Y.Z`
under the repository's address. That address and the version are written in
one place, `packaging/project.env`: the program (`tavern version`, through
`common.pri`), the Arch recipes, the AppImage's name and the release scripts
all read it there. What changed in each release is in
[CHANGELOG.md](../CHANGELOG.md).

```sh
bin/readme-screenshots --online  # first: the README's pictures as the window is now; --online also
                                 # refreshes the login step's picture from Battle.net's real page
bin/release 0.1.3 --dry-run      # try it: build every release file from HEAD into build/release/0.1.3
bin/release 0.1.3                # on a clean tree: check, build, and print the git commands that publish it
packaging/ci/try-gate            # run the check workflow's gate here, in a fresh Arch system
```

`bin/release` checks that the version, the changelog's section for it and
the tag agree, then builds into `build/release/<version>/` what a person
downloads, installers and no archive to unpack:

| File | What |
| --- | --- |
| `Tavern-<version>-x86_64.AppImage` | `bin/package-appimage --commit`; run, it offers to install itself |
| `tavern-<version>-1-x86_64.pkg.tar.zst` | the Arch package for `sudo pacman -U`, built from the commit in a clean Arch system without root (`packaging/aur/clean-build --commit`) |
| `SHA256SUMS` | the two files' SHA-256 |
| `release-notes.md` | a "How to install" block, then the version's section of the changelog |

There is no source archive among them: GitHub adds its own "Source code"
links to every release. `bin/release` creates no tag and pushes nothing; it
prints the commands. Pushing the tag starts
`.github/workflows/release.yml`, which runs the same script on the tag and
publishes the files; every push and pull request runs the gate in
`.github/workflows/check.yml`.

## The AUR recipes, kept for later

The AUR is not used yet; on Arch, the release's package file is the way to
install Tavern. The recipes are kept in the repository and checked, so they
are ready if that changes: `tavern` (the latest release) and `tavern-git`
(the newest commit), generated from `packaging/aur/PKGBUILD.in` and
`pkgbuild/PKGBUILD`'s shared part.

```sh
packaging/aur/generate           # write the AUR recipes (bin/check's aur stage checks them)
packaging/aur/clean-build        # build both in a clean Arch system and run namcap, no root needed
packaging/aur/archive-sum 0.1.3  # after a tag is published: the SHA-256 of GitHub's source archive
```

The `tavern` recipe builds from GitHub's "Source code (tar.gz)" of the tag;
because it carries the tag's commit, its checksum exists only after the
release: `packaging/aur/archive-sum VERSION` downloads it, checks that it
holds exactly what `git archive` gives for the tag here and prints the
SHA-256, and `packaging/aur/generate --release VERSION --sha256 SUM`
records it.
