<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Packaging Tavern for other distributions

Tavern's own package is the Arch one (`pkgbuild/`, `bin/install`). For other
x86-64 Linux distributions there is an **AppImage**: one executable file that
carries the program, the stand-in libraries and the Qt it was built with,
and uses the machine's own C library, graphics drivers, sound and fonts.

```sh
bin/package-appimage                 # build build/packaging/Tavern-<version>-x86_64.AppImage
bin/package-appimage --commit HEAD   # the same, from a commit instead of the working tree
bin/package-appimage --check         # build, then check it on clean Debian, Ubuntu and Fedora
bin/package-appimage --base ubuntu-26.04   # build on Ubuntu 26.04 instead of Debian 13 ("Which base")
packaging/appimage/check FILE [SYSTEM...]   # only the check, of an AppImage built before
packaging/test-build debian-13       # build with -Werror and run the unit tests inside Debian 13
packaging/test-build ubuntu-26.04    # the same inside Ubuntu 26.04 (its compiler's defaults)
packaging/aur/clean-build            # build the AUR recipes in a clean Arch system and check them with namcap
packaging/ci/try-gate                # the "check" workflow's gate job (bin/check) in a fresh Arch system, here
packaging/ci/try-gate --like-docker  # the same under the container's conditions bubblewrap can give
packaging/ci/on-ext4 'COMMAND'       # one command with /tmp on ext4, in a small virtual machine
```

No root is needed and nothing is installed on the machine that builds. Why
an AppImage and not a Flatpak is in "Why not Flatpak" below.

## Files

| Path | What |
| --- | --- |
| `pins.sh` | every download: URL, version, SHA-256, and where each sum comes from |
| `lib/common.sh` | pinned downloads, and the throwaway systems: unpack a base image, enter it with bubblewrap as root (user namespace with your subordinate ids) or as an ordinary user, remove it |
| `lib/oci.py` | lists the layers of an OCI image (Fedora's container image), each checked against its digest |
| `lib/build-system.sh` | runs inside a build system as its root: the build's packages (and, for `test-build`, the tests' own) from Debian's or Ubuntu's archive |
| `test-build` | the whole tree built with warnings as errors and `bin/test` run inside a build system, as an ordinary user |
| `lib/arch.sh` | a fresh Arch Linux system without root: Arch's official bootstrap tarball (pinned, with its SHA-256) unpacked under `build/packaging/systems`, pacman pointed at a mirror and its keyring made; for `aur/clean-build` and `ci/try-gate` |
| `aur/generate` | writes the AUR recipes `aur/tavern` and `aur/tavern-git` from `aur/PKGBUILD.in` (`--check`: whether they are up to date) |
| `aur/clean-build` | builds the AUR recipes in a clean Arch system (only base-devel and their declared dependencies) as an ordinary user, checks them with namcap and runs the built program without a display |
| `ci/gate-in-arch` | what the "check" workflow runs in an archlinux container: the gate's packages (as root), then `bin/check` as an ordinary user |
| `ci/try-gate` | the same gate job here, before a push: `ci/gate-in-arch` in a fresh Arch system from `lib/arch.sh`, on a copy of the tree; logs in `build/packaging/ci`. With `--like-docker`, under what the workflow's container gives that bubblewrap can give too: `/tmp` on overlayfs, a process 1 that never collects orphans (`ci/no-reaper`), no capabilities, a `/dev/shm` of 64 MB, no new user or mount namespaces |
| `ci/no-reaper` | process 1 for `try-gate --like-docker`: runs a command and collects only that one process, as the container's `tail -f /dev/null` collects none |
| `ci/on-ext4` | runs one command with `/tmp` on ext4 (the file system under the workflow's container and most homes), which an unprivileged user cannot mount: a virtual machine of the running kernel (QEMU and KVM, `ci/on-ext4-init.c` as its only program) with `/usr`, `/etc` and the repository shared read-only |
| `appimage/build-inside.sh` | runs inside the build system: program, synthetic build for the check, stand-ins, AppDir, linuxdeploy, appimagetool |
| `appimage/check` | the check on clean systems |
| `appimage/host-libraries.sh` | installs in a check system the libraries a desktop has and the AppImage leaves out |
| `appimage/check-inside.sh` | runs inside each check system as an ordinary user |

## How it is built

`bin/package-appimage`, every download pinned in `pins.sh` and checked
against its SHA-256 before use:

1. Unpacks the base (`--base`, by default `APPIMAGE_BASE` in `pins.sh`:
   **Debian 13**, the official `debian:trixie` image; or the **Ubuntu
   26.04.1 LTS base** tarball) under
   `build/packaging/systems/<base>-build` and enters it with
   bubblewrap inside a user namespace that maps you to root and your
   subordinate ids (`/etc/subuid`) to its other users, so `apt` works as on
   a real system. Visible inside: that tree, the checkout's sources
   read-only at `/src` (never `build/`, `reference/`, `userdata/` or
   `.git`), the work directory at `/work`, the pinned tools at `/tools`,
   and this machine's `/etc/resolv.conf`.
2. Installs the build's packages from the base's own archive (release,
   updates, security; `lib/build-system.sh`), once; a stamp remembers the
   list. Every installed version is written next to the AppImage
   (`*.build-packages.txt`). `--archive URL` takes them from elsewhere, for
   example a `snapshot.ubuntu.com` or `snapshot.debian.org` date.
3. Builds the program, `libtavern-login.so` and the stand-ins
   (`stubs/build --strict`), as `pkgbuild/PKGBUILD` does, with warnings as
   errors and the base compiler's own defaults; and the synthetic build
   generator (`tests/synthetictool`), whose build the check plans from
   (`*.synthetic` next to the image; not part of the image). Measures which
   Chromium the bundled Qt WebEngine is (`*.build-base`).
4. Lays out the AppDir with the program, the login library and `stubs/`
   side by side in `usr/bin` (the program finds them beside its real file
   through `/proc/self/exe`, `src/engine/programdir.h`), Tavern's desktop
   entry, the icons and the licence. Not the login's entry and D-Bus
   service file: see "Desktop integration and the login callback".
5. Copies the libraries with **linuxdeploy** and its **Qt plugin**: Qt, the
   QML modules the window imports, Qt WebEngine with `QtWebEngineProcess`
   and its resources, the xcb, Wayland and offscreen platform plugins (and,
   by hand, the Wayland shell, decoration and graphics plugins, which the
   Qt plugin does not copy under Qt 6.10's names), TLS, image formats.
   Left out on purpose, as linuxdeploy's exclude list says: glibc, the C++
   library, the GL, EGL and GBM loaders, X11, xcb and Wayland client
   libraries, fontconfig, freetype, harfbuzz, ALSA, zlib. The stand-ins are
   added afterwards, unchanged, because they are loaded into the game.
6. Measures what the result needs of the system: the newest `GLIBC_`
   symbol version any file inside asks for (`*.glibc-needed`) and every
   library no file inside provides (`*.host-libraries.txt`).
7. Packs it with **appimagetool** and the pinned **type2 runtime**.

## Which Qt

The code builds on **Qt 6.8** and later. Three lines used `QString +
QStringView`, which Qt introduced in 6.9
(https://doc.qt.io/qt-6/qstring.html: "These functions were introduced in
Qt 6.9"); they are written for 6.8 now, with the same result
(`src/engine/installlayout.cpp`: `QString::append(QStringView)`;
`src/engine/objectstore.cpp`: `QString::first`;
`src/fetch/networksource.cpp`: `QStringView::toString`). `packaging/test-build
debian-13` builds the whole tree with Debian 13's Qt 6.8.2 and GCC 14 with
warnings as errors and found no other place. Nothing older than 6.8 was
tried.

The window's tests measured faults that were the font's, not Qt's: Debian
and Ubuntu resolve "sans-serif" to **DejaVu Sans**, which is wider than the
Liberation Sans the tests had been run with. Run on this machine's Qt 6.12
with only DejaVu installed, `layoutOfEveryState` showed the same faults as
on Qt 6.8.2, and each was a real one for a person on such a system:
"Game decides" cut short beside the volume sliders (a fixed width), the
progress line cut short at the narrowest window, the buttons reaching the
version line and "Start over…" falling below the window at the narrowest
window, and accent-coloured words on a hovered button at 4.22:1 contrast.
They are fixed in `src/app/qml` (VolumeSlider, ProgressBlock, Main,
ActionButton), and the tests pass on Qt 6.12 in both fonts, and in DejaVu
on Qt 6.8.2 (Debian 13) and Qt 6.10.2 (Ubuntu 26.04). `packaging/test-build` puts
DejaVu and Liberation into its systems; `--fonts dejavu|liberation` limits
fontconfig to one of them.

The tests that assumed this project's own machine pass or skip plainly in
those systems now: the launch tests find the C library through the loader
(`dladdr` of `gnu_get_libc_version`) instead of Arch's `/usr/lib/libc.so.6`;
the test of ACLs for uid 65534 and the test of a `/tmp` owned by another
user say in one line that the user namespace has neither, and skip; the
environment check no longer depends on the order `env` prints in; and a
missing program may end in an exit report with status 255 (Qt 6.8.2) or a
failure to start (Qt 6.12), which the window shows as the same "Hearthstone
did not start."
The folder tests declare the room of every disk (`TAVERN_TEST_FREE_BYTES`,
`src/locations/foldercheck.h`), so they do not need 14 GB free in the
temporary directory.

## Which base

The base decides the oldest C library the image runs on and which Qt and
Qt WebEngine it carries; WebEngine is the Chromium that shows the
Battle.net login page inside the window. Measured on 2026-11-30:

| Base | Qt | Image needs | Qt WebEngine |
| --- | --- | --- | --- |
| `debian-13` (default) | 6.8.2 | `GLIBC_2.39`, `GLIBCXX_3.4.32` | Chromium 122.0.6261.171, security fixes up to 132.0.6834.111 |
| `ubuntu-26.04` | 6.10.2 | `GLIBC_2.43` | Chromium 134.0.6998.208, security fixes up to 144.0.7559.96 |

(The WebEngine numbers are `qWebEngineChromiumVersion()` and
`qWebEngineChromiumSecurityPatchVersion()` of each base's
`libqt6webenginecore6`; Debian's trixie-security archive held no newer
qt6-webengine than the release's 6.8.2+dfsg-4.)

Debian 13 is the default because the image exists to reach other
distributions: built there it starts on Debian 13, Ubuntu 24.04 LTS and
everything newer, where Ubuntu 26.04's needs only systems released since
2026. The cost is the login page's browser engine: about a year of
Chromium security fixes fewer (up to 132 against 144). What limits it:
the window shows only Battle.net's login and the identity providers its
policy names, over HTTPS (`src/login/loginpolicy.h`), not arbitrary pages;
and "Log in with the system browser" uses the person's own, current
browser. Whoever wants the newer engine and has glibc 2.43 builds with
`--base ubuntu-26.04` (or changes `APPIMAGE_BASE`).

## Which systems

The AppImage built on Debian 13 needs of the machine: x86-64; **glibc 2.39
or newer** (the newest symbol any file inside asks for, `*.glibc-needed`)
and a C++ library with `GLIBCXX_3.4.32` (GCC 13 or newer); the 25
libraries in `*.host-libraries.txt`, which every desktop has; a GL driver;
and FUSE to mount itself, or `--appimage-extract-and-run` without it.

`packaging/appimage/check` unpacks the official base image of Debian 13,
Ubuntu 24.04 LTS, Ubuntu 26.04 LTS and Fedora 45, installs in it only the
libraries above, one font and the CA certificates (a base image is not a
desktop), and then, as an ordinary user with nothing of this machine's
`/usr` visible and an empty home: starts the AppImage, runs `tavern folder
--json` and checks the stand-ins are found beside the program, `tavern plan`
on the synthetic build the image was built with (or a recording in
`build/recordings`; without either it says the plan was not checked),
checks that the image carries no system copy of the login's entry and
that `tavern login --remove-appimage-entry` runs, `tavern status` and
`tavern install --dry-run` against Blizzard's servers, and `tavern open`
on Qt's offscreen platform for eight seconds with the login library loaded
and no missing QML module or plugin; then the self-install's journey
(below): `self-status` offers to install, `self-install` from the image
writes the copy (byte for byte the image), the launcher entry naming it,
the icons, the login entry and the `tavern` link, the installed copy runs
(`tavern version`, `self-status` saying it is the installed copy), and
`self-uninstall` run from that copy leaves the listing of `~/.local` and the
XDG directories exactly as it was before the install. The two entries are
checked with `desktop-file-validate` on the machine that runs the check
(the clean systems stay without desktop-file-utils). On a glibc older than
needed it shows that the image fails to start for exactly that reason.

Result on 2026-11-30, the image built on Debian 13: all of it passed on
Debian 13 (glibc 2.41), Ubuntu 24.04.5 LTS (2.39), Ubuntu 26.04.1 LTS
(2.43) and Fedora 45 (2.44), the self-install's journey included (9 icons,
the copy run through `~/.local/bin/tavern`, 42 entries listed before the
install and the same 42 after the removal, both entries without a
complaint from `desktop-file-validate`). None of the four is older than the image
needs, so the "does not start" path was not shown this time.

What the check cannot show: the game's real graphics and sound path (no
GPU, display or sound server in the namespace; the window runs offscreen),
the desktop integration on a real session (launcher entry, icon, the
`blizzard-hearthstone://` handler, D-Bus activation; `tests/login` shows the
login's part on a private bus, below), a real Battle.net login, Qt
WebEngine's sandbox under a distribution's restrictions on user namespaces
(Ubuntu's AppArmor rule for unprivileged user namespaces in particular),
and mounting through FUSE (the image is run unpacked).

Mounting through FUSE was tried once on the machine that builds (Arch
Linux, fuse3's setuid `/usr/bin/fusermount3`), on 2026-11-30, with the image
run as a file, `env -i`, a throwaway `HOME` and XDG directories and Qt's
offscreen platform: `--appimage-mount` mounted it (`fuse.Tavern-0.1.0-x86_64.AppImage`
in `/proc/self/mountinfo`, gone after it stopped); `version`, `self-status`,
`folder --json` and `self-install` ran from the mounted image, the
installed copy ran (`version`, and `self-status` through the
`~/.local/bin/tavern` link), its entry passed `desktop-file-validate`, and
`self-uninstall` from the copy left the home as it was. The runtime looks
for `fusermount3` or `fusermount` in `$PATH` (or `$FUSERMOUNT_PROG`): with
neither there, or with `/usr/bin/fusermount3` hidden in a user namespace,
it prints "Cannot mount AppImage, please check your FUSE setup", points at
`--appimage-extract` and ends with status 127. `--appimage-extract-and-run`
works then; `$APPIMAGE` still names the file, and `self-install` through it
writes entries that start the copy with `APPIMAGE_EXTRACT_AND_RUN=1`
(Tavern sees that the image's files are not on a FUSE mount).

How Tavern tells the two ways apart (`runningExtractedAndRun` in
`src/login/appimageentry.h`, which the self-install and the login's
entries both ask): the pinned runtime (type2-runtime 20251108, commit
dd6cebe, `src/runtime/runtime.c`) sets `APPIMAGE`, `APPDIR` and `ARGV0`
either way, and `OWD` only when it mounts. Extracting, chosen by the
variable `APPIMAGE_EXTRACT_AND_RUN` (any value) or by the option
`--appimage-extract-and-run`, which it takes out of the arguments and
which leaves no variable behind, it unpacks into
`$TMPDIR/appimage_extracted_<MD5 of the image>` (`/tmp` without
`TMPDIR`); mounting, `APPDIR` is a FUSE mount, `$TMPDIR/.mount_<name><random>`.
So Tavern looks at where `APPDIR` is: not on FUSE means extracted.
Measured on 2026-11-30 with a small image built by appimagetool on that
runtime, whose `AppRun` printed its environment: the three ways gave
the values above, `OWD` unset in both extracting ones (type2-runtime
issue #23).

That mode leaves its unpacked copy behind. The runtime's source removes
`$TMPDIR/appimage_extracted_<MD5>` after the program ends (unless
`NO_CLEANUP` is set), but the pinned binary did not: in the same
measurement the directory was still there after each run, with status
0 and nothing printed, by the variable and by the option alike. A later
run of the same image reuses that directory (same name); every other
image or version adds one of its own (for Tavern 0.1.0 the size of its
AppDir, 401 MB by `du -sh`), until the temporary directory is cleared (at
reboot, where `/tmp` is a tmpfs). Removing them by hand is safe while no image started
that way is running.

## The image installs itself

A downloaded AppImage installs nothing by being there. Tavern's image
installs itself when asked (the first run's "Install Tavern on this
computer", Settings, or `tavern self-install`; `src/selfinstall/selfinstall.h`),
in the person's home and without root:

- the copy: `~/.local/lib/tavern/Tavern.AppImage`, written under a
  temporary name, flushed, compared byte for byte with the running image,
  mode 0755, then renamed into place. Why there: `~/.local/lib` is the
  user's counterpart of `/usr/lib` in systemd's file-hierarchy(7), where the
  package keeps the program (`/usr/lib/tavern`), as `~/.local/bin` is of
  `/usr/bin`. Not `~/Applications` (no Linux standard names it, and a
  visible folder invites moving or deleting the file the entries name), not
  `$XDG_DATA_HOME/tavern-app` (the data directory is for data, and the name
  is one letter from `$XDG_DATA_HOME/tavern`, where older settings proposed
  the Tavern folder), and never inside the Tavern folder, which can move or
  be removed with the game;
- the launcher entry `$XDG_DATA_HOME/applications/tavern.desktop`: the
  image's own `usr/share/applications/tavern.desktop` with `Exec` and
  `TryExec` naming the copy (quoted as the Desktop Entry Specification
  says, through the same code as the login entry, and prefixed with `env
  APPIMAGE_EXTRACT_AND_RUN=1` when the image was started that way), and a
  marker line;
- the icons from the image's own `usr/share/icons/hicolor` into
  `$XDG_DATA_HOME/icons/hicolor`;
- the login's entry and D-Bus service file (below), naming the copy;
- `~/.local/bin/tavern`, a link to the copy, only when that directory
  exists and nothing has the name; the result says whether `~/.local/bin`
  is on `PATH` and which `tavern` a terminal finds first;
- `$XDG_STATE_HOME/tavern/self-install.json`, the record: every file with
  its SHA-256 (and the identity of the copy), the link and its target, and
  the directories the install made. It is written before the first file,
  so a removal after a kill knows what is Tavern's.

`update-desktop-database` runs on the applications directory when it is
installed; `gtk-update-icon-cache` only where an `icon-theme.cache` is
already there (a cache made in the user's hicolor directory would then have
to be kept current by every program adding an icon). Missing tools are not
an error.

A newer image run later offers to update the copy: `self-install` replaces
the copy (the same checks) and keeps everything else. An older image is
refused unless `--force`. `self-uninstall` removes the record's files only
while each still has the recorded checksum (or, for the link, target);
anything changed by hand stays and is named. It works from the copy itself
(Linux keeps the running file's data until it ends; nothing is read from it
afterwards). `--remove-game` also removes the Tavern folder's own entries
(`src/locations/places.h` `isOwnName`; the person's files stay, and the
folder goes only when it is empty) and Tavern's settings, state and cache
directories, with the game's lock held, so never while the game runs or
an install or repair is going on.

With a system package of Tavern installed too, the copy's entries have the
package's desktop file IDs, so the copy's hide the package's (XDG data
directory order): the applications menu starts the copy until it is
removed, and then the package's entries serve again. Nothing of the
package is touched. It is the login entry's rule (below): the copy whose
button was pressed last wins.

Kill points (`TAVERN_CRASH_AT`, as the installer's) sit between every step
of install and removal; `tests/selfinstall` kills at each and shows every
file as it was or as it is meant to be, and that the same command run
again finishes.

## Desktop integration and the login callback

Logging in inside the window needs nothing more than the image.
Logging in through the system browser needs the browser to hand
`blizzard-hearthstone://...` back to Tavern, through the login's desktop
entry `local.tavern.Login.desktop` (DBusActivatable) and its D-Bus service
file. A package installs both in system directories with `Exec` naming
`/usr/bin/tavern`; the image's own `usr/share` is invisible to the desktop,
so the image does not carry them at all (an integration tool copying them
out would install an entry that cannot work).

Instead the program writes them (`src/login/appimageentry.h`): the
self-install writes them for the copy, and, started from an image, the
login view's **Send browser logins to Tavern** button first writes, into
the person's data directory,

- `$XDG_DATA_HOME/applications/local.tavern.Login.desktop` with
  `Exec="<image>" login --callback %u`, and
- `$XDG_DATA_HOME/dbus-1/services/local.tavern.Login.service` with
  `Exec='<image>' login --dbus-activated`,

each atomically and with mode 0644, asks the session bus to read its
service directories again, and then makes the entry the handler as before
(`xdg-mime default`). The image's path is quoted by each file's own rule:
the Desktop Entry Specification's double quotes and string escapes, and
what dbus-daemon 1.16 was measured to read (the file's escapes first, then
words split as a shell does, so single quotes with every backslash
doubled). A path with a line break or a `%` is refused with a plain
sentence: GIO looks for an entry's program before it undoes `%%` and then
drops the entry. Started with `APPIMAGE_EXTRACT_AND_RUN=1` (no FUSE),
both files start the image the same way.

While an installed copy exists, a Tavern run from another image file (a
newer download run once, or the image that just installed itself) names
the copy in these files, not itself, so the browser keeps coming back
through the Tavern that stays (`loginAppImage`).

Which `$APPIMAGE` is believed: the runtime sets it and `$APPDIR` for the
program and everything it starts, so a terminal or editor shipped as an
AppImage passes its own on. Tavern takes them only when its own program
lies inside `$APPDIR` and `$APPIMAGE` is a regular file that starts like a
type 2 AppImage. Whoever can set the variables could run anything as this
user anyway; the checks are against that mistake, not an attack.

Every file Tavern writes starts with a marker line; a file at either name
without it is never replaced or removed, and the button says which file is
in the way. When the image was moved or deleted, the next Tavern sees that
the files name another path (or a missing one) and the login view offers
the same button while it waits for the browser. GIO ignores an entry whose
program is missing, so without the repair the browser would find no
handler at all.

If a package of Tavern is installed too, the files in the data directory
hide its files of the same name (XDG Base Directory order for the entry,
`<standard_session_servicedirs/>` order for the service). Either copy
brings the login to whichever Tavern window waits, as both use the same
callback socket. The copy whose button was pressed last wins: an image's
button writes its files, and the installed Tavern's button removes files
an image wrote, so the package's own serve again; an installed Tavern
whose data directory never saw an image is not affected. `tavern login
--remove-appimage-entry` removes Tavern's two files by hand (for example
before deleting the image); there is no window button for it.

`tests/login` (`appImageEntryReachesTheLogin`) shows it with a real
dbus-daemon on a private bus, a real `gio open` and throwaway data
directories: a stand-in image at a path with a space, quotes, `$` and a
backslash, the files written, the login brought back by D-Bus and by the
Exec line, the image moved and the files repaired, an installed Tavern
removing files that name a deleted image, and files Tavern did not write
left as they were.

## Why not Flatpak

Considered and set aside for now (the decision document has the details):
Tavern starts another program, the Unity player it downloads, which inside
a Flatpak would run in Tavern's sandbox on the runtime's libraries instead
of the machine's; the Tavern folder may be anywhere under the home folder
or on another disk, which needs `--filesystem=host` and leaves little of
the sandbox; `xdg-mime` cannot make a sandboxed entry the URL handler, and
exported entries and D-Bus names must start with the application id, which
`local.tavern.Login` would have to match; Flatpak moves `$XDG_CONFIG_HOME`
and `$XDG_DATA_HOME` under `~/.var/app/<id>`, so settings and the default
Tavern folder would differ from a native install; and it cannot be checked
the way the AppImage is (flatpak-builder, a runtime and SDK of more than a
gigabyte, a sandbox inside the check's sandbox).

## Disk

Measured under `build/packaging` on 2026-11-30: the downloads 225 MB, the
two build systems with their packages 1.4 GB (Debian 13) and 1.5 GB
(Ubuntu 26.04), the AppImage's work directory 0.8 GB, the AppImage 152 MB,
each `test-build` copy 0.2 to 0.4 GB; about 4.4 GB stay. A check unpacks
each system fresh, with the image unpacked in its home (up to about 2 GB
more while it runs), and removes both after it. Removing `build/packaging`
needs the same user namespace, since the build systems' files belong
partly to your subordinate ids:

```sh
unshare --user --map-root-user --map-auto python3 -I tools/workdir.py delete \
    --by bin/package-appimage --within build build/packaging
```
