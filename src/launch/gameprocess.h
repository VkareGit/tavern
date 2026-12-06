// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The running game: started from a LaunchSpec, watched without blocking,
// stopped on request. Written from our trials with a copy of the game (the
// program and its output; the game does not end by itself in a test and is
// stopped from outside) and one rule of our own: forking a process that runs
// a Qt event loop breaks both processes, so the child is started by
// QProcess, which execs at once and never runs Qt code in the child.
//
// The child gets a session of its own (setsid), for two reasons: a Ctrl+C
// in Tavern's terminal must not hit the game behind Tavern's back, and a
// prefix such as gamescope starts the game as its grandchild, so stopping
// sends the signal to the whole process group, not only to the process
// Tavern started. stdin is /dev/null; stdout and stderr go, merged, to the
// spec's output log (appended), written by the kernel, not through Tavern.
//
// stop() sends SIGTERM to the group and, if the game is still running when
// the grace period ends, SIGKILL. finished() always comes, exactly once,
// after started(); if the program cannot be executed at all, failedToStart()
// comes instead of both.
//
// A run that ends by itself within earlyExitMs of starting is a failed
// start (without a working setup the game dies about 2 s in); its
// report carries the end of Player.log (only if this run wrote it) and of
// the output log, so the user sees why.

#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

#include <chrono>
#include <optional>

#include "launchresult.h"
#include "launchspec.h"
#include "processref.h"

namespace tavern::launch {

inline constexpr qint64 earlyExitMs = 15000;
inline constexpr int logTailLines = 40;

struct ExitReport {
    enum class Outcome : quint8 {
        // Ended by itself after earlyExitMs.
        Exited,
        // Ended by itself within earlyExitMs: the start failed.
        FailedStart,
        // Ended after stop() was called.
        Stopped,
    };
    Outcome outcome = Outcome::Exited;
    // The exit status when the process exited; 0 when a signal ended it.
    int exitCode = 0;
    // The signal that ended it (SIGTERM, SIGKILL, SIGSEGV...), 0 if none.
    int signal = 0;
    qint64 runtimeMs = 0;
    // When the process started, in milliseconds since the epoch (the wall
    // clock), so the game's own logs of this run can be told from older ones.
    qint64 startedAtMs = 0;
    // stop() had to escalate to SIGKILL.
    bool killed = false;
    QString playerLog;
    QString playerLogTail;
    QString outputLog;
    QString outputTail;
};

QString nameOf(ExitReport::Outcome outcome);

class GameProcess : public QObject {
    Q_OBJECT
public:
    explicit GameProcess(LaunchSpec spec, QObject *parent = nullptr);
    ~GameProcess() override;

    // Opens the output log and starts the process; returns at once. A
    // failure here (the log cannot be opened, already started) means nothing
    // was started and no signal will come.
    LaunchStatus start();

    // SIGTERM to the game's process group now, SIGKILL after `grace`.
    // Does nothing when the game is not running.
    void stop(std::chrono::milliseconds grace = std::chrono::seconds(10));

    bool isRunning() const;
    qint64 processId() const;
    // Milliseconds since started(), or 0.
    qint64 elapsedMs() const;
    // A run that ends by itself within this many milliseconds is a failed
    // start; earlyExitMs unless set (the tests use a shorter one).
    void setEarlyExitMs(qint64 ms) { m_earlyExitMs = ms; }
    const LaunchSpec &spec() const { return m_spec; }

signals:
    void started(qint64 processId);
    void finished(const tavern::launch::ExitReport &report);
    void failedToStart(const tavern::launch::LaunchFailure &failure);

private:
    void onStarted();
    void onFinished(int exitCode, QProcess::ExitStatus status);
    void onError(QProcess::ProcessError error);
    void signalGroup(int signal);

    LaunchSpec m_spec;
    QProcess m_process;
    QTimer m_killTimer;
    QElapsedTimer m_clock;
    qint64 m_pid = 0;
    // The child as one process (processref.h): every signal goes through it,
    // so none reaches a later process that got the same number.
    std::optional<ProcessRef> m_ref;
    qint64 m_startedAtMs = 0;  // wall clock, to tell this run's Player.log from an old one
    bool m_stopRequested = false;
    bool m_killed = false;
    bool m_started = false;
    qint64 m_earlyExitMs = earlyExitMs;
};

// The last `lines` lines of a text file, at most 64 KiB read from its end.
QString tailOfFile(const QString &path, int lines = logTailLines);

} // namespace tavern::launch
