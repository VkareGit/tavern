// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The login's desktop entry and D-Bus service file for a Tavern that runs
// from an AppImage.
//
// An installed package ships local.tavern.Login.desktop and
// local.tavern.Login.service in the system's directories, with Exec lines
// that name /usr/bin/tavern and `tavern`. An AppImage installs nothing, and
// the copies inside the image are invisible to the desktop. So the "Send
// browser logins to Tavern" button of a Tavern started from an image first
// writes both files into the person's own data directory, with Exec naming
// the image's path, and then makes the entry the handler as before
// (logincontroller.h). This file writes, inspects and removes those two
// files; nothing here starts a process or touches Qt WebEngine.
//
// Sources:
//  - Where: the XDG Base Directory Specification ($XDG_DATA_HOME, default
//    ~/.local/share, searched before $XDG_DATA_DIRS,
//    https://specifications.freedesktop.org/basedir-spec/latest/), the
//    Desktop Entry Specification's "Desktop File ID" (an entry in
//    $XDG_DATA_HOME/applications hides one of the same ID in a system
//    directory, .../desktop-entry-spec/latest/file-naming.html), and
//    dbus-daemon(1) <standard_session_servicedirs/>
//    ($XDG_DATA_HOME/dbus-1/services comes before the $XDG_DATA_DIRS ones,
//    and the first directory that has a name wins).
//  - The Exec key of a desktop entry
//    (https://specifications.freedesktop.org/desktop-entry-spec/latest/exec-variables.html):
//    an argument with a reserved character is put in double quotes, inside
//    which `"`, `` ` ``, `$` and `\` take a backslash; and the string
//    escapes of the file (`\\` for a backslash) apply on top, so one
//    backslash in a quoted argument is written as four. A `%` would be
//    written `%%`, but GIO (GLib 2.86, own measurement with `gio mime`)
//    looks for the program before it undoes that and then ignores the
//    entry, so a path with a `%` is refused instead. GIO also ignores an
//    entry whose program is not there: an entry for a deleted image does
//    not exist for GNOME's launcher at all (the browser then has no handler).
//  - The Exec key of a D-Bus service file: measured with dbus-daemon 1.16
//    (own measurement, tests/login appImageEntryReachesTheLogin and the
//    trial it came from): the file's values are unescaped first (`\\`
//    becomes `\`; a lone backslash before another character makes the
//    file unreadable and the name not activatable), then the line is split
//    the way a POSIX shell splits words (single quotes keep everything
//    literally; `'\''` puts a quote inside). So an argument is put in
//    single quotes, a `'` becomes `'\''`, and every backslash is doubled.
//  - The AppImage runtime: the type 2 runtime sets $APPIMAGE to the image's
//    real path and $APPDIR to where it is mounted or unpacked, for the
//    program it starts and everything that inherits its environment
//    (https://docs.appimage.org/packaging-guide/environment-variables.html);
//    an image starts with an ELF header whose bytes 8 to 10 are "AI" and 2
//    (https://github.com/AppImage/AppImageSpec, "Type 2 image format").
//
// Which copy wins when a system package of Tavern is installed too: the
// files in the data directory hide the package's (same desktop file ID,
// same D-Bus name), so after the button of an image was pressed the browser
// comes back through the image; through either copy the login reaches
// whichever Tavern window waits for it (the callback socket is the same,
// callbackchannel.h). The package's own login keeps working as long as no
// image ever wrote these files, and when the image they name is gone the
// installed Tavern shows the same button, which removes them so the
// package's files serve again. Files Tavern did not write are never
// replaced or removed: a marker line says which are Tavern's.

#include <QString>
#include <QStringList>

#include <optional>

namespace tavern::login {

// The first line of both files Tavern writes; a file without it is not
// Tavern's.
inline constexpr char appImageEntryMarker[] =
    "# Written by Tavern for its AppImage (tavern-appimage-entry); Tavern replaces or removes this file.";
// The key of the desktop entry that names the image (Desktop Entry
// Specification: keys starting with X- are for extensions).
inline constexpr char appImageKey[] = "X-Tavern-AppImage";

// The AppImage this process runs from, or empty when it does not run from
// one. Taken from $APPIMAGE and $APPDIR, believed only when they describe
// this process (appImageFrom).
QString runningAppImage();

// Where `tavern self-install` keeps its copy of the image under the home
// folder `home` (src/selfinstall/selfinstall.h says why there).
QString installedAppImagePath(const QString &home);

// The image the login's files should name: the installed copy when this
// Tavern runs from another image (a downloaded file run once more, or the
// one that just installed itself) and the copy is there, so the browser's
// login keeps coming back through the Tavern that stays; else
// runningAppImage(). Empty when this Tavern does not run from an image.
QString loginAppImage();
// The same from its inputs: the running image, and the installed copy's
// path.
QString loginAppImageFrom(const QString &running, const QString &installed);

// The decision of runningAppImage from its inputs: `image` and `appDir` are
// $APPIMAGE and $APPDIR, `program` the running executable (/proc/self/exe).
// The variables are this process's own environment, so whoever could set
// them could also run anything as this user; the checks are against
// mistakes, not attacks: both must be absolute, the program must lie inside
// `appDir` (an image's variables inherited from another AppImage, such as a
// terminal shipped as one, fail this), and `image` must be a regular file
// that starts like a type 2 AppImage. The image's canonical path, or empty
// with `why` saying which check failed.
QString appImageFrom(const QString &image, const QString &appDir, const QString &program, QString *why = nullptr);

// Whether the AppImage this process runs from was started without FUSE
// ("extract and run"), so that the entries Tavern writes must start it the
// same way (`env APPIMAGE_EXTRACT_AND_RUN=1 <image>`). The self-install and
// the login's entries both ask this one function.
//
// What the type 2 runtime does (its source, src/runtime/runtime.c of
// https://github.com/AppImage/type2-runtime at commit dd6cebe, the runtime
// pins.sh names; and own measurement with that runtime and a probe image
// whose AppRun printed its environment):
//  - mounted (the usual way): APPIMAGE, APPDIR (a FUSE mount,
//    $TMPDIR/.mount_<name><random>), ARGV0 and OWD are set;
//  - extract and run, chosen by the variable APPIMAGE_EXTRACT_AND_RUN (any
//    value) or by the option --appimage-extract-and-run (which the runtime
//    removes from the arguments and which leaves no variable): APPIMAGE,
//    APPDIR ($TMPDIR/appimage_extracted_<MD5 of the image>, a plain
//    directory) and ARGV0 are set, OWD is not (type2-runtime issue #23).
// So the mode is told by where APPDIR is: not on a FUSE file system
// (statfs(2) f_type, FUSE_SUPER_MAGIC 0x65735546 in linux/magic.h) means
// extracted. When APPDIR cannot be looked at, the variable or an APPDIR
// named appimage_extracted_* still say so. False when no image runs.
bool runningExtractedAndRun();
// The decision from its inputs: the running image (runningAppImage),
// $APPDIR, whether APPIMAGE_EXTRACT_AND_RUN is set, and what statfs said of
// APPDIR (nothing when it failed).
bool extractedAndRunFrom(const QString &image, const QString &appDir, bool variableSet, std::optional<bool> appDirOnFuse);
// statfs(2) of `path`: whether it is on a FUSE file system; nothing when
// it cannot be looked at.
std::optional<bool> onFuse(const QString &path);

// $XDG_DATA_HOME, or ~/.local/share when it is unset or not absolute.
QString userDataHome();
// $XDG_DATA_DIRS, or /usr/local/share and /usr/share when it is unset.
QStringList systemDataDirs();
// Whether a desktop entry with the file ID `id` is where launchers look for
// one: under applications/ of `dataHome` or of one of `dataDirs`.
bool desktopEntryExists(const QString &dataHome, const QStringList &dataDirs, const QString &id);

// The two files under `dataHome`.
QString appImageDesktopPath(const QString &dataHome);
QString appImageServicePath(const QString &dataHome);

// One argument for the Exec key of a desktop entry, as written in the file
// (quoting and the file's string escapes), and for the Exec key of a D-Bus
// service file. Empty when the argument cannot be written: it is empty or
// holds a control character (a line break among them) or a `%` (above).
QString desktopExecArgument(const QString &argument);
QString serviceExecArgument(const QString &argument);

// The files' contents for `image`. `extractAndRun`: the image is started
// with APPIMAGE_EXTRACT_AND_RUN=1 (the person runs it that way because the
// machine has no FUSE). Empty when the path cannot be written (above).
QByteArray appImageDesktopEntry(const QString &image, bool extractAndRun);
QByteArray appImageServiceFile(const QString &image, bool extractAndRun);

struct AppImageEntries {
    enum class File {
        // Nothing at that path.
        Absent,
        // Tavern's, exactly as it would write it now for the running image.
        Current,
        // Tavern's, but for another image or another way of starting it.
        Stale,
        // Not Tavern's (no marker, not a regular file, or unreadable).
        Foreign,
    };
    File desktop = File::Absent;
    File service = File::Absent;
    // The image Tavern's desktop entry names (its X-Tavern-AppImage), and
    // whether a file that can be run is there.
    QString namedImage;
    bool namedImageExists = false;
    // Inspected for a running image (inspectAppImageEntries `image`).
    bool imageRuns = false;

    bool anyOurs() const;
    // The browser's login comes back through these files to the image
    // the person uses now: both Current when an image runs (files that
    // name another image, even one that is still there, are repaired, since
    // that one may be deleted next), or, when no image runs, both Tavern's
    // for an image that is there.
    bool working() const;
    // Tavern's files that send the login somewhere it cannot arrive: for
    // another image, or one that is gone, or only one of the two.
    bool stale() const;
};

// What the two files under `dataHome` are, for the running `image` (empty:
// Tavern does not run from an image).
AppImageEntries inspectAppImageEntries(const QString &dataHome, const QString &image, bool extractAndRun);

struct EntryChange {
    bool ok = false;
    // A file Tavern did not write is where one of its files belongs: its
    // path, and nothing was changed.
    QString foreignPath;
    // Otherwise what failed, in English, for a details line.
    QString error;
    // The files written or removed.
    QStringList changed;
};

// Writes both files for `image` (each atomically, mode 0644; the service
// file first, so the entry never names a service that is not there yet).
// A file at either path that is not Tavern's stops it before anything is
// written.
EntryChange writeAppImageEntries(const QString &dataHome, const QString &image, bool extractAndRun);

// Removes Tavern's files (the entry first); a file that is not Tavern's is
// left as it is and named in `foreignPath`, which does not make it fail.
EntryChange removeAppImageEntries(const QString &dataHome);

// Asks the session bus (or the bus at `address`) to read its service
// directories again (org.freedesktop.DBus.ReloadConfig), so a service file
// written or removed now counts at once on a bus that does not look again
// by itself. False when there is no bus; nothing depends on it.
bool reloadBusServices(const QString &address = {});

} // namespace tavern::login
