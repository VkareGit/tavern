// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The command the engine calls before starting the game: make sure the game
// directory holds the Linux Unity player of exactly the Unity version the
// game's files name, and install or replace it when not. Written from our
// own measurements of the game's files and of Unity's packages (see
// unityversion.h, releaseapi.h, xar.h and playerfiles.h for each source).
//
// What ensurePlayer does, in order:
//
//  1. reads the required version from the game (unityversion.h);
//  2. reads the marker Tavern wrote at the last install
//     (<game>/.tavern-unity-player.json: version, revision, and size, MD5
//     and mode of each of the six files). If the marker names the required
//     version and every file on disk still has its size, mode and MD5, it
//     returns AlreadyInstalled without touching the network. The marker is
//     Tavern's own record, never a source of the version (that is the
//     game's own files);
//  3. otherwise asks Unity's release API for the version (releaseapi.h);
//  4. downloads the package into <cache>/unity-player/<version>/ in byte
//     ranges of rangeBytes appended to a ".part" file, so an interrupted
//     download resumes where it stopped; a server that ignores ranges gets
//     one whole request instead. The complete file must have the size and
//     MD5 the API gave, or it is deleted. A complete, verified package from
//     an earlier failed run is used again;
//  5. extracts the six files into a staging directory inside the game
//     directory (same file system, so the moves below are renames) and
//     verifies them (playerextract.h);
//  6. removes the marker, renames each staged file over its target (each
//     rename is atomic: a file is either the old one or the new one, never
//     half written), syncs the directories, and writes the new marker last.
//     An interruption in between leaves no marker, so the next call redoes
//     the install instead of trusting a mixed set;
//  7. deletes <cache>/unity-player entirely and the staging directory: after
//     a success nothing but the six files and the marker remains. Step 2's
//     AlreadyInstalled is a success too and deletes the cache as well: a
//     process killed between step 6 and step 7 leaves a complete package
//     there, and the next call finds the marker and stops at step 2.
//
// A new Unity version from Blizzard changes the version in the game files,
// so step 2 fails on the version and steps 3 to 7 replace the player
// (Replaced) without any question to the user.
//
// It blocks, spinning a local event loop for each download (fetch.h), so it
// needs a QCoreApplication and must run in the thread that owns it.

#include <QString>
#include <QUrl>
#include <QtGlobal>

#include <functional>
#include <optional>
#include <vector>

#include "canceltoken.h"
#include "netresult.h"
#include "playerextract.h"
#include "releaseapi.h"
#include "request.h"
#include "result.h"

namespace tavern::unity {

inline constexpr char playerMarkerName[] = ".tavern-unity-player.json";
inline constexpr char playerCacheDirName[] = "unity-player";

struct EnsureOptions {
    QUrl apiBase{QString::fromLatin1(releaseApiBase)};
    // Only for the tests' local server: accept http package URLs.
    bool allowHttp = false;
    net::Settings network{};
    // Each range request is held in memory, so it stays well under
    // network.maxMemoryBytes (64 MiB).
    qint64 rangeBytes = qint64(16) * 1024 * 1024;
    // The real answer is 103 KB.
    qint64 maxApiBytes = qint64(4) * 1024 * 1024;
    qint64 maxPackageBytes = qint64(512) * 1024 * 1024;
    ExtractLimits extract{};
    // One line per step, for the log and the command line.
    std::function<void(const QString &)> log{};
    // Stops the call: checked between the steps and between ranges, and a
    // download in flight is cancelled at once; the call then fails with
    // network Cancelled. The .part file keeps what arrived, so the next
    // call resumes.
    const CancelToken *cancel = nullptr;
    // Package bytes on disk so far (resumed ones included) and the
    // package's size, as the download goes.
    std::function<void(qint64 done, qint64 total)> progress{};
    // Failure injection, like the installer's (src/install/installer.h): an
    // error stops the call at that point as a crash would. The points:
    // "player-downloaded" (the package is complete in the cache),
    // "player-placed" (the files and the marker are in place, the cache
    // not yet deleted).
    std::function<Status(QStringView point)> checkpoint{};
};

enum class EnsureAction : quint8 {
    // The installed player matched; nothing was done.
    AlreadyInstalled,
    // There was no usable marker: first install.
    Installed,
    // The marker named another Unity version: the player was replaced.
    Replaced,
    // The marker named this version but a file had changed: reinstalled.
    Repaired,
};

QString nameOf(EnsureAction action);

struct EnsureReport {
    EnsureAction action = EnsureAction::AlreadyInstalled;
    QString version;
    // The version the marker named before, if there was a marker.
    QString previousVersion;
    QString revision;
    QUrl packageUrl;
    qint64 packageSize = 0;
    // Bytes fetched in this call (0 when the cached package was complete).
    qint64 bytesDownloaded = 0;
    bool resumed = false;
    bool cacheReused = false;
    std::vector<ExtractedFile> files;
    // Set when the install succeeded but the cache could not be removed.
    QString cleanupWarning;
};

// The result of ensurePlayer. Not a Result<EnsureReport>: ErrorKind has no
// kind for "the network failed", and the caller must be able to tell a
// download that may work later (network set) from a package or game that is
// wrong (network None).
struct EnsureOutcome {
    std::optional<EnsureReport> report;
    Error error{};
    net::NetError network = net::NetError::None;

    bool ok() const { return report.has_value(); }
};

EnsureOutcome ensurePlayer(const QString &gameDir, const QString &cacheDir, const EnsureOptions &options = {});
// The same for the game tree open at `gameFd` (the installer's staged
// tree): the staging directory, every directory and file of the player and
// its marker are made, renamed and removed beneath that handle
// (src/engine/dirhandle.h), and what is read there is read through it
// (fs::pinnedPath), so a directory swapped in under the tree's name gets
// nothing. `gameDir` names the tree in messages.
EnsureOutcome ensurePlayerAt(int gameFd, const QString &gameDir, const QString &cacheDir, const EnsureOptions &options = {});

// What the marker says, for status commands; NotFound if there is none.
struct InstalledPlayer {
    QString version;
    QString revision;
    std::vector<ExtractedFile> files;
};
Result<InstalledPlayer> readPlayerMarker(const QString &gameDir);

// Whether the files on disk are the ones the marker lists (exactly the six
// player files, each a regular file with its size, mode and MD5). Mono's
// config is compared with Tavern's dllmap block taken out (monoconfig.h),
// so the stand-in installer may add, change or lose the block without the
// player counting as damaged; a marker that recorded the config with a
// block (written before this rule) still matches while that block is there.
Status checkInstalledPlayer(const QString &gameDir, const InstalledPlayer &installed);

// Records in the marker the file `target` (one of the six) as it is now on
// disk: its size, MD5 and mode, and for Mono's config those of the file
// without Tavern's dllmap block. For a file changed after the install by
// someone who checked it first; the stand-in installer calls it after
// writing the block, which turns a marker of the earlier rule into one of
// this rule. The marker is replaced atomically. NotFound without a marker
// or an entry for `target`.
Status refreshPlayerMarker(const QString &gameDir, const QString &target);
// The same for the game tree open at `gameFd`, read and written through
// that handle; `gameDir` names it in messages.
Status refreshPlayerMarkerAt(int gameFd, const QString &gameDir, const QString &target);

} // namespace tavern::unity
