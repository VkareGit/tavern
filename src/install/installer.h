#pragma once

// Installing, updating and repairing a game directory as one transaction
// (task 25), the work behind `tavern install` (task 26) and `tavern verify`
// (task 28). Written from cards doc-2, doc-3, doc-4 (through installplan.h
// and installlayout.h), doc-5 (the Unity player, src/unity), doc-6 and
// decision 9 (the stand-ins, standins.h), doc-8 (client.config, src/game)
// and the measurements in filetree.h.
//
// The transaction. Next to the game directory G (the user's choice, say
// ~/Games/Hearthstone) Tavern keeps a side directory S = <parent>/.<name>.tavern:
//
//   S/lock        the game directory's lock (src/launch/installlock.h),
//                 shared with tavern launch and tavern selftest: one of
//                 them at a time per game directory
//   S/next/       the staged tree of the version being assembled; its
//                 .tavern/staging.json names the build, so an interrupted run
//                 of the same build resumes where it stopped
//   S/previous/   only between the two renames of the fallback below
//   S/cache/      the Unity package while it downloads (ensurePlayer)
//
// 1. The plan (installplan.h) gives every file of the build. For each one,
//    in this order, the first that applies:
//      - S/next already holds it (resume);
//      - G holds it at the same path, proven by the state's size and time
//        (installstate.h) or by hashing it: hard-linked into S/next;
//      - another path of S/next or G holds the same content: copied (a
//        reflink where the file system can);
//      - the store (objectstore.h) holds the proven object: moved;
//      - otherwise it is fetched (contentfetcher.h), and moved into S/next
//        as soon as it is stored, so the store never holds more than the
//        objects in flight.
// 2. Everything else in G is carried over as it is (hard links): the login
//    token, client.config, the player's marker, what the game wrote. Not
//    carried: the files of the old state that are not in the new plan (they
//    left the manifest), and Tavern's own files that fail their check.
// 3. Tavern's own parts are made in S/next: the Unity player (ensurePlayer,
//    a no-op when the carried player matches; its files are always carried,
//    since ensurePlayer checks them against its own marker and Mono's config
//    without the dllmap block, so a lost block never costs a download), the
//    stand-ins, their record and the dllmap block (src/launch/standins.h,
//    which refuses a stand-in set that does not cover the game's imports),
//    UnityPlayer.png (playericon.h), client.config (src/game). Skipped when
//    --only leaves out the game's data, so the result could not start
//    anyway.
// 4. Every planned file is checked to be in S/next with its size; the new
//    state, with the size and time of every file as it is now, is written
//    into S/next/.tavern/install.json; every directory of S/next is flushed.
// 5. The switch: renameat2(G, S/next, RENAME_EXCHANGE), one atomic step; S/next
//    then holds the old tree and is deleted, which frees the inodes only it
//    still used (changed and removed files). A first install renames S/next
//    to G. A file system without RENAME_EXCHANGE gets two renames (G to
//    S/previous, S/next to G); an interruption between them is rolled back
//    on the next run.
// 6. The store is pruned to the new build's metadata: no game content stays.
// 7. Still under the lock, whatever is left in S goes (S/next of an earlier
//    transaction when the run found the directory up to date, S/previous,
//    S/cache), then the lock is released, which removes S. Every run that
//    ends with success leaves nothing beside G; a run that fails or is
//    killed leaves only what the next one resumes from (S/next, the
//    package in S/cache), and a killed one its lock file too, which the next
//    run takes over.
//
// So at every moment G is either the old tree (with its state) or the new
// tree (with its state), and on a first install G does not exist until the
// complete tree is renamed to it. An interruption anywhere before step 5
// leaves G as it was; the next run reuses S/next and the store. Cost of an
// update: the changed bytes once on disk (in S/next until the switch) plus a
// hard link per unchanged file; nothing unchanged is read, copied or written.
//
// Recovery at the start of every run, with the lock held: G/.tavern/staging.json
// means the switch happened and the cleanup did not (delete the file and
// S/next, which is the old tree); G missing with S/previous present means
// the fallback stopped between its renames (rename S/previous back); S/next
// without staging.json is a leftover old tree (delete it).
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
};

QString nameOf(InstallPhase phase);

// What the installer tells its caller as it goes: a line for each step, and
// progress ticks while it downloads.
struct InstallEvent {
    InstallPhase phase = InstallPhase::Resolve;
    // A human line; empty for a progress tick.
    QString message;
    bool tick = false;
    // Phase Fetch: objects and content bytes of this run's download, and
    // body bytes received (every attempt). Phase Player: package bytes.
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
    // Resolve and plan, then report; nothing is written.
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
    // Failure injection: called at each named point of the transaction; an
    // error stops the run there, as a crash or a failing disk would (the
    // command line turns TAVERN_CRASH_AT=<point> into SIGKILL). The points:
    // "staged" (every file but the fetched ones is in S/next), "placed"
    // (after each object from the store is moved in), "fetched", "carried",
    // "player-downloaded" and "player-placed" (inside ensurePlayer, only
    // when it downloads: ensureplayer.h), "player", "parts", "state-written",
    // "between-renames" (only on a file system without RENAME_EXCHANGE),
    // "exchanged", "cleaned".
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

    bool ok() const { return report.has_value(); }
};

InstallOutcome installGame(const InstallSettings &settings);

// --- verify --------------------------------------------------------------------

struct VerifySettings {
    // The same fields as an install; region, locale, only and the build come
    // from the state.
    InstallSettings install;
    // Hash every file instead of trusting an unchanged size and time.
    bool deep = false;
    // Fix what is wrong (a transaction like an install of the installed
    // build); false: only report, write nothing. With repair the whole run
    // holds the game directory's lock (purpose Repair), so it is refused
    // while the game runs from the directory; without it nothing is locked
    // (the check only reads, and the directory is a complete tree at every
    // moment).
    bool repair = true;
};

struct FileProblem {
    QString path;
    // "missing", "not-a-file", "size", "content"
    QString kind;
    FileOrigin origin = FileOrigin::Blizzard;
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

    bool ok() const { return report.has_value(); }
};

VerifyOutcome verifyGame(const VerifySettings &settings);

// The side directory of a game directory: <parent>/.<name>.tavern.
QString sideDirectory(const QString &gameDir);

} // namespace tavern::install
