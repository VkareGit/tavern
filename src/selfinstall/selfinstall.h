// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A Tavern that runs from an AppImage installs itself on the computer, in
// the person's own home and without root: a copy of the image in a fixed
// place, a launcher entry with the image's icons, the login's entry and
// D-Bus service file (src/login/appimageentry.h) naming that copy, and a
// `tavern` command when ~/.local/bin is there. It removes exactly what it
// wrote, and only while each file is still what it wrote.
//
//   ~/.local/lib/tavern/Tavern.AppImage        the copy (0755)
//   $XDG_DATA_HOME/applications/tavern.desktop  the launcher entry
//   $XDG_DATA_HOME/icons/hicolor/<size>/apps/tavern.{png,svg}
//                                               the icons, from the image's
//                                               own usr/share/icons
//   $XDG_DATA_HOME/applications/local.tavern.Login.desktop and
//   $XDG_DATA_HOME/dbus-1/services/local.tavern.Login.service
//                                               the login's way back
//   ~/.local/bin/tavern                         a link to the copy, only
//                                               when the directory exists
//                                               and nothing has that name
//   $XDG_STATE_HOME/tavern/self-install.json    the record of all of it
//
// Where the copy goes. ~/.local/lib/tavern mirrors /usr/lib/tavern, where
// the package keeps the program (pkgbuild/PKGBUILD), as ~/.local/bin mirrors
// /usr/bin: systemd's file-hierarchy(7) names ~/.local/lib for a user's
// private programs and data, and ~/.local/bin for the commands
// (https://www.freedesktop.org/software/systemd/man/latest/file-hierarchy.html).
// Not ~/Applications: no Linux standard names it (it is a convention of some
// AppImage tools), and a visible folder in the home invites moving or
// deleting the copy the entries name. Not $XDG_DATA_HOME/tavern-app: the
// data directory is for data, and a name one letter from
// $XDG_DATA_HOME/tavern, the Tavern folder older settings proposed, invites
// a mistake in either direction. The copy is never inside the Tavern folder
// (that folder may move or be removed with the game).
//
// When a system package of Tavern is installed too: the launcher entry and
// the login's files have the same desktop file IDs as the package's, and
// files in $XDG_DATA_HOME hide those in $XDG_DATA_DIRS (Desktop Entry
// Specification, "Desktop File ID";
// https://specifications.freedesktop.org/desktop-entry-spec/latest/file-naming.html),
// so the applications menu starts the installed copy; removing it lets the
// package's entries serve again. The package's own files are never touched.
// It is the login entry's rule (appimageentry.h): the copy whose button was
// pressed last wins.
//
// Other sources: the Desktop Entry Specification for the entry's keys
// (Exec quoting through appimageentry's desktopExecArgument, TryExec,
// https://specifications.freedesktop.org/desktop-entry-spec/latest/recognized-keys.html);
// the Icon Theme Specification for the hicolor directories
// (https://specifications.freedesktop.org/icon-theme-spec/latest/);
// update-desktop-database(1) and gtk-update-icon-cache(1) for the caches;
// rename(2), fsync(2) and symlink(2) for the steps that must not be seen
// half done.
//
// Kill points (TAVERN_CRASH_AT=<point>[:<n>], as the installer's; the tests
// kill at each one): self-install-recorded, self-install-copied,
// self-install-icon (once per icon), self-install-entry, self-install-login,
// self-install-command, self-install-done; self-uninstall-recorded,
// self-uninstall-entry, self-uninstall-icon (once per icon),
// self-uninstall-login, self-uninstall-command, self-uninstall-copy,
// self-uninstall-game (once per entry of the Tavern folder),
// self-uninstall-settings (once per directory), self-uninstall-done. A kill
// at any of them leaves every file either as it was or as it is meant to
// be, and the same command run again finishes.

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <functional>

namespace tavern::selfinstall {

// Where everything goes. fromEnvironment reads HOME and the XDG variables
// (an unset or relative one counts as unset); the tests build their own.
struct Places {
    QString home;
    QString dataHome;
    QStringList dataDirs;
    QString configHome;
    QString stateHome;
    QString cacheHome;
    // $PATH, for whether the command can be typed.
    QStringList path;

    static Places fromEnvironment();
    static Places under(const QString &home);

    QString copyDirectory() const;
    QString copyPath() const;
    QString desktopPath() const;
    QString iconsRoot() const;
    QString commandDirectory() const;
    QString commandPath() const;
    QString manifestPath() const;
};

// The Tavern that runs now.
struct Running {
    // The AppImage it runs from (appimageentry.h runningAppImage), empty
    // when it does not run from one.
    QString image;
    // Where the image's files are ($APPDIR: its mount, or the directory it
    // was unpacked to); the icons are taken from there.
    QString appDir;
    QString version;
    // Started without FUSE (login::runningExtractedAndRun: the variable
    // APPIMAGE_EXTRACT_AND_RUN or the option --appimage-extract-and-run):
    // the entries start the copy with APPIMAGE_EXTRACT_AND_RUN=1.
    bool extractAndRun = false;
    // The program's own file (/proc/self/exe, links resolved). Outside an
    // AppImage it tells a system package (below /usr, where packages put
    // programs: the Filesystem Hierarchy Standard 3.0, chapter 4,
    // https://refspecs.linuxfoundation.org/FHS_3.0/fhs/ch04.html; Tavern's
    // own package uses /usr/lib/tavern) from a build of the sources run
    // where it was built, or from anywhere else.
    QString program;

    static Running fromProcess();
};

// Whether `program` lies below /usr (Running::program).
bool fromSystemPackage(const QString &program);

// The plain refusal outside an AppImage: a package's, or a build's.
QString notFromAppImageSentence(const Running &running);

struct Status {
    // Package: a system package's program; Source: a program built from
    // the sources and run from anywhere but /usr; neither installs itself.
    enum class Kind { Package, Source, InstalledCopy, OtherImage };
    enum class Copy {
        // Nothing at the copy's place and no record.
        None,
        // Installed as recorded.
        Installed,
        // An install or a removal was stopped half way; running the same
        // command again finishes it.
        Unfinished,
        // The record names a copy that is not there any more, or not as it
        // was written (replaced or changed by hand).
        Changed,
        // A file at the copy's place that Tavern did not record.
        Foreign,
    };
    enum class Offer { None, Install, Update };

    Kind kind = Kind::Package;
    QString runningImage;
    QString runningVersion;
    Copy copy = Copy::None;
    QString copyPath;
    // The copy's version as recorded; empty when unknown.
    QString copyVersion;
    bool entry = false;
    int icons = 0;
    bool loginEntries = false;
    QString commandPath;
    // The link in ~/.local/bin is Tavern's.
    bool command = false;
    // ~/.local/bin is one of $PATH's directories.
    bool commandOnPath = false;
    // The first `tavern` on $PATH, when it is not the link (a package's
    // /usr/bin/tavern, for example).
    QString commandFirstOnPath;
    // A launcher entry tavern.desktop in a system data directory (a
    // package), hidden by the copy's while that is installed.
    QString packageEntry;
    // Recorded files that are no longer what Tavern wrote.
    QStringList changed;
    Offer offer = Offer::None;

    QJsonObject toJson() const;
    QString toText() const;
};

Status inspect(const Places &places, const Running &running);

struct Options {
    // install: replace a newer copy, or a copy Tavern did not record.
    bool force = false;
    // uninstall: also the Tavern folder's own entries and Tavern's
    // settings, state and cache directories.
    bool removeGame = false;
    // Called at each kill point by name.
    std::function<void(QStringView)> killPoint;
    // update-desktop-database and gtk-update-icon-cache, when they are
    // installed; the tests turn them off.
    bool refreshCaches = true;
};

struct Outcome {
    bool ok = false;
    // Why it failed or was refused, in English; `kind` for scripts:
    // "not-appimage", "downgrade", "foreign-copy", "busy", "usage", "io".
    QString error;
    QString kind;
    // Paths written or removed, and those left as they were because they
    // are not (or no longer) what Tavern wrote.
    QStringList changed;
    QStringList leftAlone;
    // What a person reads, one sentence per line.
    QStringList notes;
    Status status;
    QJsonObject toJson() const;
    QString toText() const;
};

Outcome install(const Places &places, const Running &running, const Options &options);
Outcome uninstall(const Places &places, const Running &running, const Options &options);

// "1.2.3" against "1.10.0": negative, zero or positive; 0 also when either
// is not X.Y.Z.
int compareVersions(const QString &a, const QString &b);
bool isVersion(const QString &text);

// TAVERN_CRASH_AT=<point>[:<n>]: SIGKILL at the n-th visit of the point;
// empty when the variable is not set.
std::function<void(QStringView)> crashInjection();

} // namespace tavern::selfinstall
