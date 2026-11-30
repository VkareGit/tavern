# Packaging Tavern for other distributions

Tavern's own package is the Arch one (`pkgbuild/`, `bin/install`). For other
x86-64 Linux distributions there is an **AppImage**: one executable file that
carries the program, the stand-in libraries and the Qt it was built with,
and uses the machine's own C library, graphics drivers, sound and fonts.

```sh
bin/package-appimage                 # build build/packaging/Tavern-<version>-x86_64.AppImage
bin/package-appimage --commit HEAD   # the same, from a commit instead of the working tree
bin/package-appimage --check         # build, then check it on clean Debian, Ubuntu and Fedora
packaging/appimage/check FILE [SYSTEM...]   # only the check, of an AppImage built before
```

No root is needed and nothing is installed on the machine that builds. Why
an AppImage and not a Flatpak is written down in the project's Backlog
documents (the packaging decision); the short form is in "Why not Flatpak"
below.

## Files

| Path | What |
| --- | --- |
| `pins.sh` | every download: URL, version, SHA-256, and where each sum comes from |
| `lib/common.sh` | pinned downloads, and the throwaway systems: unpack a base image, enter it with bubblewrap as root (user namespace with your subordinate ids) or as an ordinary user, remove it |
| `lib/oci.py` | lists the layers of an OCI image (Fedora's container image), each checked against its digest |
| `appimage/build-inside.sh` | runs inside the build system: packages, program, stand-ins, AppDir, linuxdeploy, appimagetool |
| `appimage/check` | the check on clean systems |
| `appimage/host-libraries.sh` | installs in a check system the libraries a desktop has and the AppImage leaves out |
| `appimage/check-inside.sh` | runs inside each check system as an ordinary user |

## How it is built

`bin/package-appimage`, every download pinned in `pins.sh` and checked
against its SHA-256 before use:

1. Unpacks the official **Ubuntu 26.04.1 LTS base** tarball under
   `build/packaging/systems/ubuntu-26.04-build` and enters it with
   bubblewrap inside a user namespace that maps you to root and your
   subordinate ids (`/etc/subuid`) to its other users, so `apt` works as on
   a real system. Visible inside: that tree, the checkout's sources
   read-only at `/src` (never `build/`, `reference/`, `userdata/` or
   `.git`), the work directory at `/work`, the pinned tools at `/tools`,
   and this machine's `/etc/resolv.conf`.
2. Installs the build's packages from the Ubuntu archive (release, updates,
   security), once; a stamp remembers the list. Every installed version is
   written next to the AppImage (`*.build-packages.txt`). `--archive URL`
   takes them from elsewhere, for example a `snapshot.ubuntu.com` date.
3. Builds the program, `libtavern-login.so` and the stand-ins
   (`stubs/build --strict`), as `pkgbuild/PKGBUILD` does.
4. Lays out the AppDir with the program, the login library and `stubs/`
   side by side in `usr/bin` (the program finds them beside its real file
   through `/proc/self/exe`, `src/engine/programdir.h`), the desktop
   entries, the login's D-Bus service file, the icons and the licence.
5. Copies the libraries with **linuxdeploy** and its **Qt plugin**: Qt, the
   QML modules the window imports, Qt WebEngine with `QtWebEngineProcess`
   and its resources, the xcb, Wayland and offscreen platform plugins (and,
   by hand, the Wayland shell, decoration and graphics plugins, which the
   Qt plugin does not know under Qt 6.10's names), TLS, image formats.
   Left out on purpose, as linuxdeploy's exclude list says: glibc, the C++
   library, the GL, EGL and GBM loaders, X11, xcb and Wayland client
   libraries, fontconfig, freetype, harfbuzz, ALSA, zlib. The stand-ins are
   added afterwards, unchanged, because they are loaded into the game.
6. Measures what the result needs of the system: the newest `GLIBC_`
   symbol version any file inside asks for (`*.glibc-needed`) and every
   library no file inside provides (`*.host-libraries.txt`).
7. Packs it with **appimagetool** and the pinned **type2 runtime**.

## Which Qt

The code needs **Qt 6.9 or later**. On Debian 13's Qt 6.8.2 the build stops
at `QString + QStringView`, which Qt introduced in 6.9
(https://doc.qt.io/qt-6/qstring.html: "These functions were introduced in
Qt 6.9"), in three lines: `src/engine/installlayout.cpp`,
`src/engine/objectstore.cpp`, `src/fetch/networksource.cpp`. With those
three lines written for 6.8 (`.toString()` on the view), the program, the
login library and the window tests built and ran on Qt 6.8.2; nothing older
was tried. Ubuntu 26.04 LTS (Qt 6.10.2) is the oldest maintained release
that builds the code as it stands.

## Which systems

The AppImage needs of the machine: x86-64; **glibc 2.43 or newer** (Ubuntu
26.04's own Qt, GLib, GnuTLS and Little CMS ask for `GLIBC_2.43`); the
libraries in `*.host-libraries.txt`, which every desktop has; a GL driver;
and FUSE to mount itself, or `--appimage-extract-and-run` without it.

`packaging/appimage/check` unpacks the official base image of Debian 13,
Ubuntu 24.04 LTS, Ubuntu 26.04 LTS and Fedora 45, installs in it only the
libraries above, one font and the CA certificates (a base image is not a
desktop), and then, as an ordinary user with nothing of this machine's
`/usr` visible and an empty home: starts the AppImage, runs `tavern folder
--json` and checks the stand-ins are found beside the program, `tavern plan`
on a recorded build, `tavern status` and `tavern install --dry-run` against
Blizzard's servers, and `tavern open` on Qt's offscreen platform for eight
seconds with the login library loaded and no missing QML module or plugin.
On a glibc older than needed it shows that the image fails to start for
exactly that reason.

What the check cannot show: the game's real graphics and sound path (no
GPU, display or sound server in the namespace; the window runs offscreen),
the desktop integration on a real session (launcher entry, icon, the
`blizzard-hearthstone://` handler, D-Bus activation), a real Battle.net
login, Qt WebEngine's sandbox under a distribution's restrictions on user
namespaces (Ubuntu's AppArmor rule for unprivileged user namespaces in
particular), and mounting through FUSE (the image is run unpacked).

## Desktop integration and the login callback

An AppImage installs nothing: no launcher entry, no `tavern` in `PATH`, no
URL handler. The entries are inside the image (`usr/share/applications`,
`usr/share/dbus-1/services`), and integration tools (AppImageLauncher, Gear
Lever, appimaged) install the main one. The login needs more: the browser
hands `blizzard-hearthstone://...` to the entry `xdg-mime` names, and the
"Send browser logins to Tavern" button names `local.tavern.Login.desktop`.
For an AppImage that entry must be written into
`$XDG_DATA_HOME/applications` with `Exec=` the image's own path (the
runtime sets `$APPIMAGE`) and `login --callback %u`, and, for D-Bus
activation, `$XDG_DATA_HOME/dbus-1/services/local.tavern.Login.service`
with `Exec=` the image's path and `login --dbus-activated` (the shipped
file names `/usr/bin/tavern`). The program does not write them today, so
logging in through the system browser works from an AppImage only after
writing both by hand; logging in inside the window does not depend on them.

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
build system with its packages 1.4 GB, the work directory 1 GB, the
AppImage 158 MB; about 2.5 GB stay. A check unpacks each system fresh, with
the image unpacked in its home (up to about 2 GB more while it runs), and
removes both after it. Removing `build/packaging` needs the same user namespace, since
the build system's files belong partly to your subordinate ids:

```sh
unshare --user --map-root-user --map-auto python3 -I tools/workdir.py delete \
    --by bin/package-appimage --within build build/packaging
```
