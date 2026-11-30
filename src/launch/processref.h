// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A process known by its number and its start time, held so that a signal
// meant for it never reaches a process that got the same number later.
// Used for every signal Tavern sends to a game: its own
// child (gameprocess.h) and a game another Tavern started and left running,
// found through the lock's record (installlock.h, the window's Stop).
//
// Written from proc_pid_stat(5) (field 22, starttime;
// https://man7.org/linux/man-pages/man5/proc_pid_stat.5.html), pidfd_open(2)
// and pidfd_send_signal(2) (https://man7.org/linux/man-pages/man2/pidfd_open.2.html,
// https://man7.org/linux/man-pages/man2/pidfd_send_signal.2.html), kill(2)
// and setsid(2) for process groups; the rules below are the project's own
// design.
//
// A process number is reused once the process has ended and its parent has
// collected it; the pair (number, start time from /proc/<pid>/stat field 22)
// names one process for as long as the machine runs. Where the kernel has
// it (Linux 5.3 and later), the reference also holds a pidfd
// (pidfd_open(2)): the descriptor stays bound to the one process, so "is it
// still the same process" is answered by the kernel, not by comparing
// numbers read at two moments.
//
// The game runs in a session of its own (setsid), so its process group id
// is its own number, and a stop signals the whole group (a prefix's
// children too). signalGroup() delivers through the pidfd, never to a
// number: pidfd_send_signal(2) with
// PIDFD_SIGNAL_PROCESS_GROUP (Linux 6.9) reaches the group whose id is this
// process's own kernel pid, which a process that gets the same number later
// does not have, even after the game itself has ended and been collected.
// On an older kernel the flag is refused, and only the process itself is
// signalled through its pidfd; so is a process that leads no group. Without
// a pidfd (before Linux 5.3) nothing is sent.

#include <QString>
#include <QtGlobal>

#include <optional>

namespace tavern::launch {

// Field 22 of /proc/<pid>/stat, the start time in clock ticks since boot;
// empty when the process is gone or /proc cannot be read.
QString processStartTime(qint64 pid);

// Whether the process `pid` has ended but its parent has not collected it
// (state Z or X in field 3 of /proc/<pid>/stat): a zombie runs nothing and
// holds nothing but its number. A parent that never collects (process 1 of
// a container whose first program is not an init, such as the check
// workflow's `tail -f /dev/null`) leaves it so for good, and kill(2) with
// signal 0 still succeeds on it. False when the process is gone or /proc
// cannot be read.
bool processIsZombie(qint64 pid);

class ProcessRef {
public:
    // The process `pid`, if it runs now (a zombie counts) and started at
    // `startTime`; an empty `startTime` takes whatever process has the
    // number now. nullopt when there is none or it is another process.
    static std::optional<ProcessRef> open(qint64 pid, const QString &startTime = {});

    ProcessRef(ProcessRef &&other) noexcept;
    ProcessRef &operator=(ProcessRef &&other) noexcept;
    ProcessRef(const ProcessRef &) = delete;
    ProcessRef &operator=(const ProcessRef &) = delete;
    ~ProcessRef();

    qint64 pid() const { return m_pid; }
    const QString &startTime() const { return m_start; }
    // Whether the kernel holds this reference by a pidfd (else by number
    // and start time).
    bool pinned() const { return m_pidfd >= 0; }

    // The process has not been collected yet: running, stopped or a zombie.
    bool alive() const;

    // `signal` to the process group this process leads, under the rule
    // above. Returns whether it was sent to at least one process.
    bool signalGroup(int signal) const;

private:
    ProcessRef() = default;

    int m_pidfd = -1;
    qint64 m_pid = 0;
    QString m_start;
};

} // namespace tavern::launch
