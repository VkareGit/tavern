// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Installing, updating and repairing a game directory as one transaction,
// the work behind `tavern install` and `tavern verify`. Written from
// installplan.h and installlayout.h (the files and their places), src/unity
// (the Unity player), src/launch/standins.h (the stand-ins; no Blizzard file
// is changed), src/game (client.config) and the measurements in filetree.h;
// the sources of each are named there.
//
// The transaction. Next to the game directory G (the user's choice, say
// ~/Games/Hearthstone) Tavern keeps a side directory S = <parent>/.<name>.tavern:
//
//   S/lock        the game directory's lock (src/launch/installlock.h),
//                 shared with tavern launch and tavern selftest: one of
//                 them at a time per game directory
//   S/transaction.json  the record of the one transaction that has work
//                 in S: the game's name, its install id, the transaction id
//                 and the identity (device, inode) of the tree it replaces;
//                 written before anything else of the transaction, removed
//                 after its clean-up
//   S/next/       the staged tree of the version being assembled; its
//                 .tavern/staging.json names the build and the transaction,
//                 so an interrupted run of the same build resumes where it
//                 stopped; it is made as S/incoming-<transaction> and renamed,
//                 so it never exists without its marker; made 0700, so the
//                 links to the live files it holds are reachable by no one
//                 else until the switch gives its root G's own mode and
//                 access lists; the run opens it once, when it
//                 makes it or proves it its own on a resume, and from then
//                 on every write, link, rename, mode change, directory and
//                 removal in it, and every read of what was placed there
//                 (the journal, the reconciliation, the final state), goes
//                 through that handle and handles opened beneath it
//                 (src/engine/dirhandle.h), never through the name S/next:
//                 a directory swapped in under that name meanwhile gets
//                 nothing, and the switch publishes only that tree. The
//                 Unity player and the stand-ins are made through it too;
//                 what they read there is read through /proc/self/fd/<the
//                 handle> (fs::pinnedPath), or by the name where /proc is
//                 not mounted. The live tree G is opened once as well: the
//                 hard links and copies of its files take their source
//                 beneath that handle
//   S/previous/   only between the two renames of the fallback below
//   S/discard-<transaction>/  a tree being deleted (set aside first, so a
//                 deletion killed half way leaves a name bound to its
//                 transaction)
//   S/cache/      the Unity package while it downloads (ensurePlayer); made
//                 0700 by the installer as S/incoming-cache-<transaction>/
//                 with its record install-id (the record's install id, the
//                 one proof that it is the install's) written and flushed
//                 inside, then renamed to S/cache in one step, so it never
//                 exists without that record. An empty one is anyone's to
//                 remove; one holding only install-id.tavern-part with a
//                 beginning of the install's id (what a Tavern that wrote
//                 the record in place left when killed) is taken over
//   S/incoming-cache-<transaction>/  the cache while it is made
//
// Everything in S and the switch itself go through handles on the parent
// and on S (src/engine/dirhandle.h): no step follows a symbolic link or
// crosses a mount point. Beside S, and outside every tree that is swapped,
// lives the login token, <parent>/.<name>.tavern-token, with <G>/token a
// link to it in every launchable tree (src/game/tokenplace.h): a login or a
// logout during an install acts on that one file and the swap cannot undo
// it.
//
// 0. Before anything is staged, the live tree is checked:
//    every entry must be a directory, a regular file or a link on G's own
//    file system, and no link may stand where Tavern writes (a planned
//    file's directory, one of its parts); otherwise the run stops having
//    changed nothing. A legacy token file in G is moved beside it.
// 1. The plan (installplan.h) gives every file of the build. For each one,
//    in this order, the first that applies:
//      - S/next already holds it (resume) and the staged tree's journal
//        (.tavern/placed.log: device, inode, size, time and MD5 of every
//        file placed with proven bytes) still describes it, or its bytes
//        hash to its content key;
//      - G holds it at the same path, proven by the state's size and time
//        (installstate.h) or by hashing it: hard-linked into S/next;
//      - another path of S/next or G holds the same content: copied (a
//        reflink where the file system can);
//      - the store (objectstore.h) holds the object and its bytes hash to
//        its key (an object left by an earlier run is hashed again; one
//        that fails goes): moved;
//      - otherwise it is fetched (contentfetcher.h), and moved into S/next
//        as soon as it is stored, so the store never holds more than the
//        objects in flight.
// 2. Everything else in G is carried over as it is (hard links, links as
//    links, directories with their own modes and access lists): client.config,
//    the player's marker, what the game wrote, and whatever else is under
//    .tavern besides Tavern's own state files. Not carried: the files of
//    the old state that are not in the new plan (they left the manifest),
//    Tavern's own files that fail their check, and the token's link (made
//    new).
// 3. Tavern's own parts are made in S/next: the token's link, the Unity
//    player (ensurePlayer, a no-op when the carried player matches; its
//    files are always carried, since ensurePlayer checks them against its
//    own marker and Mono's config without the dllmap block, so a lost block
//    never costs a download), the stand-ins, their record and the dllmap
//    block (src/launch/standins.h, which refuses a stand-in set that does
//    not cover the game's imports), UnityPlayer.png (playericon.h),
//    client.config (src/game). Skipped when --only leaves out the game's
//    data, so the result could not start anyway.
// 4. Every planned file is checked to be in S/next with its size and its
//    journal line; the new state, with the size and time of every file as
//    it is now, is written into S/next/.tavern/install.json; every
//    directory of S/next is flushed.
//    Right before the switch (after step 4, still under the lock) the live
//    tree is read again and wins over what was carried from it: every entry Tavern does not manage (not planned, not in the
//    old state, not one of its parts or the files it writes, each by its
//    exact path: nothing under .tavern or among the stand-ins is Tavern's
//    for its place alone) that was
//    replaced or added since is carried again, and what was deleted since
//    is deleted from S/next; the root's own mode and access lists go onto
//    S/next's root, which takes G's place. Only what changed is flushed
//    again.
// 5. The switch: renameat2(G, S/next, RENAME_EXCHANGE), one atomic step; S/next
//    then holds the old tree and is deleted, which frees the inodes only it
//    still used (changed and removed files). A first install renames S/next
//    to G (taking over a G that appeared meanwhile only if it holds nothing
//    but a login's token). A file system without RENAME_EXCHANGE gets two
//    renames (G to S/previous, S/next to G); an interruption between them
//    is rolled back on the next run. The tree switched out must be the one
//    the record says the transaction replaces, by its identity: G is checked before the switch and the displaced tree after
//    it (a directory that took G's name meanwhile is exchanged or renamed
//    back and the run fails), and only that tree is deleted. The tree
//    switched in must be the staged one, by the identity of the handle the
//    run made or proved it through: S/next is checked
//    before each rename and G after it, and a rename that moved another
//    tree is undone.
// 6. The store is pruned to the new build's metadata: no game content stays.
// 7. Still under the lock, what is positively this transaction's goes from
//    S (S/next with its marker, or of an earlier interrupted transaction
//    when the run found the directory up to date; the replaced tree; the
//    discard- and incoming- trees named after it; S/cache as recovery or
//    ensurePlayer left it; the record), and anything else is left there
//    with a line saying so; then the lock is released,
//    which removes S when it is empty.
//    Every run that ends with success leaves nothing beside G but the
//    token's file; a run that fails or is killed leaves only what the next
//    one resumes from (the record, S/next, the package in S/cache), and a
//    killed one its lock file too, which the next run takes over.
//
// So at every moment G is either the old tree (with its state) or the new
// tree (with its state), and on a first install G does not exist until the
// complete tree is renamed to it. An interruption anywhere before step 5
// leaves G as it was; the next run reuses S/next and the store. Cost of an
// update: the changed bytes once on disk (in S/next until the switch) plus a
// hard link per unchanged file; nothing unchanged is read, copied or written.
//
// Recovery at the start of every run, with the lock held, acts only on what
// the record proves is its transaction's and otherwise stops with an error
// naming what it found: G missing and S/previous the replaced
// tree means the fallback stopped between its renames (rename it back);
// G/.tavern/staging.json of the recorded transaction means the switch
// happened and the cleanup did not (delete the marker and S/next, the
// replaced tree); S/next being the replaced tree is a leftover (delete it);
// S/next with the recorded transaction's marker is kept for the resume;
// discard-/incoming- trees of the recorded transaction are deleted. Anything
// in S without a record, of another game or another transaction, or a name
// Tavern does not use, is left as it is. One case without a record is
// recovered: a Tavern from before the record stopped
// between the fallback's two renames, so G is missing and S/previous holds
// a whole install (its state parses and every file it lists is there with
// its size); it is renamed back to G, which deletes nothing. When S/previous
// is not such a tree, the run stops and says to move it back by hand. When
// S/next is left beside it with a staging marker (the staged tree of that
// switch), a record naming that marker's
// transaction and the install just moved back is written, and the run goes
// on as for any recorded transaction: it resumes S/next for the same build
// or discards it; S/next without a marker stops the run, named.
//
// The install makes G's parent when it is missing (a first install into a
// new folder); the lock makes nothing above S (src/launch/installlock.h).
//
// The store and the game must stay apart: the store may not be
// the game directory, its parent or a directory holding them, nor lie inside
// G or S; neither may be "/" or the home directory or one above it.
//
// "Already up to date" (no transaction) needs the state's build, every file
// with its recorded size, time and mode, and the launch check
// (src/launch/preflight.h) finding the directory launchable: the same
// definition of a sound install that tavern verify reports and repairs.
//
// Everything blocks, spinning local event loops for the network (fetch.h),
// so it needs a QCoreApplication and runs in the thread that owns it.

#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <functional>
#include <optional>

#include "canceltoken.h"
#include "contentfetcher.h"
#include "ensureplayer.h"
#include "installplan.h"
#include "installstate.h"
#include "networksource.h"
#include "result.h"

namespace tavern::install {

inline constexpr char stagingMarkerName[] = "staging.json";

enum class InstallPhase : quint8 {
    Resolve,
    Plan,
    Stage,
    Fetch,
    Player,
    Parts,
    Commit,
    Done,
    // Only in progress ticks: the files of an install compared by
    // their recorded size and time, and files read to compare their bytes
    // with their checksums. Lines about these steps keep phase Stage.
    Check,
    Hash,
};

QString nameOf(InstallPhase phase);

// What the installer tells its caller as it goes: a line for each step, and
// progress ticks while it downloads or checks files.
struct InstallEvent {
    InstallPhase phase = InstallPhase::Resolve;
    // A human line; empty for a progress tick.
    QString message;
    bool tick = false;
    // Phase Fetch: objects and content bytes of this run's download, and
    // body bytes received (every attempt). Phase Player: package bytes.
    // Phase Check: files compared of the files to compare (no bytes).
    // Phase Hash: files and bytes read of the files and bytes to read
    // (bytesReceived is bytesDone). A check reports at the start, at most
    // every InstallSettings::checkProgressIntervalMs, and at its end, from
    // the thread that called installGame or verifyGame.
    qint64 filesDone = 0;
    qint64 filesTotal = 0;
    qint64 bytesDone = 0;
    qint64 bytesTotal = 0;
    qint64 bytesReceived = 0;
};

struct InstallSettings {
    QString gameDir;
    // Empty: defaultStoreRoot().
    QString storeRoot;
    QString region = QStringLiteral("eu");
    QString locale = QStringLiteral("enUS");
    // Testing aid: only planned files whose target path starts with one of
    // these prefixes (a few hundred MB instead of 13 GB).
    QStringList only;
    // Patch service, CDN mirrors (empty: the region's hosts) and the
    // download settings; region is taken from above.
    NetworkSourceOptions network;
    FetchOptions fetch;
    // The built stand-ins (stubs/build --out); empty: no stand-ins (an
    // error when the selection would otherwise be launchable).
    QString standInsDir;
    unity::EnsureOptions unity;
    // Install this build rather than the one the patch service names (a
    // repair by tavern verify keeps the installed build).
    std::optional<VersionRecord> pinned;
    // Resolve and plan, then report; nothing is written, the store included
    // (it is opened read-only, objectstore.h).
    bool dryRun = false;
    // Testing aid: switch with the two-rename fallback even where the file
    // system can exchange, so the tests reach that path on any disk.
    bool withoutExchange = false;
    // The caller holds the game directory's lock already (tavern verify
    // takes it once for the check and the repair); otherwise the install
    // takes it (purpose Install) and is refused while the game runs, a
    // self-test runs or another install runs.
    bool lockHeld = false;
    const CancelToken *cancel = nullptr;
    std::function<void(const InstallEvent &)> onEvent;
    // The shortest time between two progress ticks of phases Check and Hash
    // (a few dozen a second at most, however many files).
    qint64 checkProgressIntervalMs = 50;
    // Failure injection: called at each named point of the transaction; an
    // error stops the run there, as a crash or a failing disk would (the
    // command line turns TAVERN_CRASH_AT=<point> into SIGKILL). The points:
    // "staged" (every file but the fetched ones is in S/next), "placed"
    // (after each object from the store is moved in), "fetched", "carried",
    // "cache-record" (the cache's record written and flushed, not yet
    // named), "player-downloaded" and "player-placed" (inside ensurePlayer,
    // only when it downloads: ensureplayer.h), "player", "parts",
    // "state-written", "between-renames" (only on a file system without
    // RENAME_EXCHANGE), "exchanged", "cleaned".
    std::function<Status(QStringView point)> checkpoint;
};

struct InstallReport {
    QString gameDir;
    QString version;
    quint32 buildId = 0;
    Md5 buildConfig{};
    Md5 cdnConfig{};
    // Nothing had to change: the state's build is the target and every file
    // passed its check; no transaction was made.
    bool upToDate = false;
    bool firstInstall = false;
    // The versions and cdns tables came over https only (networksource.h).
    bool patchServiceAuthenticated = false;
    bool dryRun = false;
    // Blizzard files of the target and their bytes.
    qint64 files = 0;
    quint64 bytes = 0;
    // Where each one came from.
    qint64 keptFromStaging = 0;
    qint64 linkedFromLive = 0;
    qint64 copiedLocally = 0;
    qint64 fromStore = 0;
    qint64 fetchedFiles = 0;
    // Files of the live tree hashed to prove they could be kept.
    qint64 rehashed = 0;
    // Files of the old state that left the manifest.
    qint64 removed = 0;
    // Other files of the live tree carried over.
    qint64 carried = 0;
    // The download: distinct objects, their content bytes, HTTP requests
    // and body bytes received.
    qint64 fetchObjects = 0;
    quint64 fetchBytes = 0;
    qint64 requests = 0;
    qint64 bytesReceived = 0;
    // Tavern's parts; empty when skipped.
    QString unityAction;
    QString unityVersion;
    qint64 unityBytesDownloaded = 0;
    QStringList standIns;
    // "module: function" for each function the game imports and the
    // stand-ins lack, answered by Tavern's default (src/launch/standins.h).
    QStringList standInDefaults;
    bool partsSkipped = false;
    // The plan's totals, before --only.
    qint64 planFiles = 0;
    quint64 planBytes = 0;
    qint64 planObjects = 0;
    quint64 planDownloadBytes = 0;
    qint64 elapsedMs = 0;
    // Store content bytes left after the prune (0 on success).
    qint64 storeContentBytes = 0;
};

// Not a Result: a cancelled run is neither a success nor a failure of the
// install, and the command line exits differently for it.
struct InstallOutcome {
    std::optional<InstallReport> report;
    Error error{};
    bool cancelled = false;
    // A stable name for errors the user acts on in a particular way, from
    // src/launch (launchresult.h: "game-running", "install-running",
    // "selftest-running", "stand-ins-outdated", ...); empty otherwise.
    QString errorKind;
    // What the command line suggests doing about the error (a command to
    // run), kept apart from the message so the window, which shows the
    // message under "Show details", never shows a command; empty when
    // there is nothing to suggest.
    QString action{};

    bool ok() const { return report.has_value(); }
};

InstallOutcome installGame(const InstallSettings &settings);

// --- verify --------------------------------------------------------------------

struct VerifySettings {
    // The same fields as an install; region, locale, only and the build come
    // from the state. Also from a state that lost rows (it fails only the
    // rules on its rows, installstate.h): then the files to check are the
    // recorded build's plan for the recorded selection, and a state from
    // before "selectedFiles" that lists no file of the game is sound when
    // that plan selects nothing. The settings' own are
    // used only when there is no readable state at all.
    InstallSettings install;
    // Hash every file instead of trusting an unchanged size and time.
    bool deep = false;
    // Fix what is wrong (a transaction like an install of the installed
    // build); false: only report, write nothing. With repair the whole run
    // holds the game directory's lock (purpose Repair), so it is refused
    // while the game runs from the directory; without it nothing is locked
    // (the check only reads, and the directory is a complete tree at every
    // moment), and the launch check only inspects (a
    // missing token link is reported as the problem "token-link", not put
    // back, and the token lock is not taken).
    bool repair = true;
};

struct FileProblem {
    QString path;
    // "missing", "not-a-file", "size", "mode", "content"
    QString kind;
    FileOrigin origin = FileOrigin::Blizzard;
};

// A problem of the install as a whole rather than of one file.
struct InstallProblem {
    // "state": the state file is broken or incomplete; "launch:<kind>":
    // what the launch check finds (src/launch/preflight.h, kinds from
    // launchresult.h), the same check tavern launch makes.
    QString kind;
    QString message;
};

struct VerifyReport {
    QString gameDir;
    QString version;
    qint64 checked = 0;
    // Unchanged size and time, taken as intact without reading.
    qint64 fast = 0;
    // Read and hashed (all of them with deep).
    qint64 hashed = 0;
    quint64 hashedBytes = 0;
    // Hashed because size or time changed, and found intact.
    qint64 touched = 0;
    QList<FileProblem> problems;
    QList<InstallProblem> installProblems;
    // A state was made for a directory that had none.
    bool adopted = false;
    // Repair ran (problems were found and repair is on).
    std::optional<InstallReport> repair;
    // Only the recorded times were refreshed (no file changed).
    bool stateRefreshed = false;
    qint64 checkMs = 0;
    qint64 elapsedMs = 0;
};

struct VerifyOutcome {
    std::optional<VerifyReport> report;
    Error error{};
    bool cancelled = false;
    QString errorKind;
    // As InstallOutcome::action.
    QString action{};

    bool ok() const { return report.has_value(); }
};

VerifyOutcome verifyGame(const VerifySettings &settings);

// The side directory of a game directory: <parent>/.<name>.tavern.
QString sideDirectory(const QString &gameDir);

} // namespace tavern::install
