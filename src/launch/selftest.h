// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The unattended start test after a game update (task 33): start the game
// headless, watch its log for the stages of a healthy start, stop it, and
// say passed, failed or inconclusive. Written from card doc-8 ("Karta:
// uruchomienie gry") F1, F3, F6 and F8, and draft-8 (an occasional hang in
// the audio set-up before any game code runs).
//
// How it runs the game (doc-8 F8), so that it needs no display, no token
// and never touches the user's home or login:
//  * -batchmode -nographics -logFile <work>/Player.log, SDL_VIDEODRIVER=dummy
//    (without it the player crashes about 2 s in, doc-8 F4);
//  * an environment built from nothing (PATH, LANG and the variables above):
//    no DISPLAY, WAYLAND_DISPLAY or XDG_RUNTIME_DIR reach the game, so it
//    cannot open a window or reach the user's sound server;
//  * HOME and the XDG directories inside a throwaway work directory (src/game
//    gameLaunch() with that root), USER a fixed sandbox name;
//  * the working directory is <work>/cwd holding a copy of client.config and
//    no token. The game reads both client.config and the stand-in's token
//    file relative to its working directory (doc-8 F1, doc-6 F7), so a
//    logged-in install's real token is never read, and even if it were, it
//    is encrypted for the user's own name, not the sandbox name.
// The game writes its own logs into the game directory, Logs/Hearthstone_<time>/
// (doc-8 F6). The self-test moves the ones its runs made into
// <work>/game-logs/ when it ends (and removes Logs/ if it made it), so
// running it after every update leaves nothing behind in the game directory
// (draft 22); the result names where they went, and they go with the work
// directory after a pass unless it is kept.
//
// It holds the game directory's lock (installlock.h, purpose SelfTest) for
// the whole run, so it is refused while the game is played, installed or
// repaired from that directory, and they are refused while it runs.
//
// The stages, in order (doc-8 F8), with the time from the process start to
// the first line of each:
//   engine      "Initialize engine version: "  (player and data fit)
//   assemblies  "- Loaded All Assemblies"      (Mono and the managed DLLs)
//   startup     "[Startup] Startup stage Start" (OSXWindowManagement stand-in)
//   battlenet   "[Startup] Startup stage ConnectingToBattlenet" (CoreFoundation
//               stand-in, client.config): the healthy-start marker
//   login       "[Login] Failed to get token to respond to login challenge":
//               Battle.net answered and the game reached the point where it
//               needs a token. Passed = this line, after all the others.
//
// Verdicts:
//   passed        every stage, no failure line within settleMs after the last
//   failed        a failure line (Caught fatal signal, DllNotFoundException,
//                 EntryPointNotFoundException, Crash!!!), the game ended by
//                 itself, it did not reach "battlenet" within the timeout, or
//                 the preflight check found the install unlaunchable
//   inconclusive  the game reached "battlenet" but no answer came within the
//                 timeout (no network?), or it stalled before "startup" twice:
//                 no new log line for stallSeconds before the startup stage is
//                 the audio-set-up hang of draft-8; the first stall is retried
//                 once and the result says so
//
// It blocks, running a local event loop, so it needs a QCoreApplication.

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <chrono>
#include <optional>
#include <vector>

#include "gameprocess.h"
#include "preflight.h"

namespace tavern::launch {

struct SelfTestOptions {
    QString gameDirectory;
    // Empty: a new directory under the system's temporary directory.
    QString workDirectory;
    // Keep the work directory (logs, the game's home) even after a pass.
    // After a failed or inconclusive run it is always kept.
    bool keepWork = false;
    int timeoutSeconds = 90;
    int stallSeconds = 20;
    int settleMs = 2000;
    std::chrono::milliseconds stopGrace{10000};
    // Added to the game's environment, e.g. MONO_LOG_LEVEL=debug.
    QStringList extraEnvironment;
    // Take the game directory's lock (installlock.h). Off only for a caller
    // that holds it already.
    bool takeLock = true;
};

struct StageTime {
    QString name;
    QString marker;
    // From the process start; -1 if the stage was not reached.
    qint64 ms = -1;
};

struct SelfTestAttempt {
    std::vector<StageTime> stages;
    bool stalled = false;
    bool timedOut = false;
    QString firstError;
    QString lastLine;
    ExitReport exit;
    QString startFailure;
};

struct SelfTestResult {
    enum class Verdict : quint8 { Passed, Failed, Inconclusive };
    Verdict verdict = Verdict::Failed;
    QString reason;
    QString unityVersion;
    // "Product = 37.0.0.0, Data = 37003" as the running game reports it.
    QString gameVersion;
    // The build Tavern's installer recorded (<game>/.tavern/install.json,
    // "version", e.g. 37.0.2.256589.255790); empty without that file.
    QString installVersion;
    QString firstError;
    PreflightReport preflight;
    std::vector<SelfTestAttempt> attempts;
    bool retried = false;
    QString workDirectory;
    bool workKept = false;
    // The game's own log directories this run made, where they are now
    // (moved out of the game directory into <work>/game-logs).
    QStringList newGameLogs;
    // The lock was held by someone else: nothing was started, and the
    // verdict says nothing about the install.
    std::optional<LaunchFailure> refused;
    // A stale lock left by a process that is gone was taken over.
    QString lockNote;
    qint64 totalMs = 0;
};

QString nameOf(SelfTestResult::Verdict verdict);

// 0 passed, 1 failed, 2 inconclusive: the exit status of `tavern selftest`.
int exitStatusOf(SelfTestResult::Verdict verdict);

SelfTestResult runSelfTest(const SelfTestOptions &options);

QJsonObject toJson(const SelfTestResult &result);
QJsonObject toJson(const PreflightReport &report);
QJsonObject toJson(const LaunchFailure &failure);
QJsonObject toJson(const ExitReport &report);

// The stage markers and the failure markers, for the tests.
// Moves the directory `from` to `to` (which must not exist): one rename
// where it can, else (across file systems) a copy of the whole tree, every
// file read back and compared, and only then is `from` removed. Plain files
// and directories only: anything else (a symlink, a socket, a FIFO), a part
// that cannot be copied or a copy that differs leaves `from` as it was and
// removes the partial copy (DRAFT-54). Returns whether it moved; `why` says
// what stopped it. `tryRename` false goes straight to the copy (tests).
bool moveDirectoryTree(const QString &from, const QString &to, QString *why = nullptr, bool tryRename = true);

const std::vector<StageTime> &selfTestStages();
const QStringList &failureMarkers();

} // namespace tavern::launch
