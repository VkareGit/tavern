// SPDX-License-Identifier: GPL-3.0-or-later
// See processref.h. pidfd_open(2) and
// pidfd_send_signal(2) (PIDFD_SIGNAL_PROCESS_GROUP since Linux 6.9):
// https://man7.org/linux/man-pages/man2/pidfd_open.2.html
// and https://man7.org/linux/man-pages/man2/pidfd_send_signal.2.html;
// /proc/<pid>/stat field 22: https://man7.org/linux/man-pages/man5/proc_pid_stat.5.html

#include "processref.h"

#include <QFile>

#include <cerrno>
#include <csignal>
#include <functional>

#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

namespace tavern::launch {

namespace testing {
// For the tests only (tests/launch declares it): called right before a
// group signal is delivered, to make a process number change hands there.
std::function<void()> beforeGroupSignal;
} // namespace testing

namespace {

// Through syscall(2), so a C library without the wrappers still builds;
// -1 with ENOSYS on a kernel without them.
int openPidfd(pid_t pid)
{
#ifdef SYS_pidfd_open
    return int(::syscall(SYS_pidfd_open, pid, 0));
#else
    static_cast<void>(pid);
    errno = ENOSYS;
    return -1;
#endif
}

// pidfd_send_signal(2)'s flag for the process group the pidfd's process
// leads (Linux 6.9; <linux/pidfd.h> clashes with <fcntl.h>, so the value
// is spelled here).
constexpr unsigned int signalProcessGroup = 1U << 2;

int sendThroughPidfd(int pidfd, int signal, unsigned int flags = 0)
{
#ifdef SYS_pidfd_send_signal
    return int(::syscall(SYS_pidfd_send_signal, pidfd, signal, nullptr, flags));
#else
    static_cast<void>(pidfd);
    static_cast<void>(signal);
    static_cast<void>(flags);
    errno = ENOSYS;
    return -1;
#endif
}

} // namespace

QString processStartTime(qint64 pid)
{
    if (pid <= 0)
        return {};
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly))
        return {};
    const QByteArray line = stat.read(4096);
    // The command name (field 2) is in parentheses and may hold spaces and
    // parentheses, so fields are counted after the last ')'.
    const qsizetype close = line.lastIndexOf(')');
    if (close < 0)
        return {};
    const QList<QByteArray> fields = line.mid(close + 2).split(' ');
    // fields[0] is field 3 (state), so field 22 is fields[19].
    return fields.size() > 19 ? QString::fromLatin1(fields.at(19)) : QString();
}

bool processIsZombie(qint64 pid)
{
    if (pid <= 0)
        return false;
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly))
        return false;
    const QByteArray line = stat.read(4096);
    // Field 3 (state) follows the last ')' and a space.
    const qsizetype close = line.lastIndexOf(')');
    if (close < 0 || close + 2 >= line.size())
        return false;
    const char state = line.at(close + 2);
    return state == 'Z' || state == 'X';
}

std::optional<ProcessRef> ProcessRef::open(qint64 pid, const QString &startTime)
{
    if (pid <= 0)
        return std::nullopt;
    ProcessRef ref;
    ref.m_pid = pid;
    ref.m_pidfd = openPidfd(pid_t(pid));
    // Read after the pidfd is open: if the start time still matches, the
    // descriptor is bound to the process that has it.
    const QString now = processStartTime(pid);
    if (now.isEmpty() || (!startTime.isEmpty() && now != startTime))
        return std::nullopt;
    ref.m_start = now;
    if (!ref.alive())
        return std::nullopt;
    return ref;
}

ProcessRef::ProcessRef(ProcessRef &&other) noexcept
    : m_pidfd(other.m_pidfd), m_pid(other.m_pid), m_start(std::move(other.m_start))
{
    other.m_pidfd = -1;
    other.m_pid = 0;
}

ProcessRef &ProcessRef::operator=(ProcessRef &&other) noexcept
{
    if (this != &other) {
        if (m_pidfd >= 0)
            ::close(m_pidfd);
        m_pidfd = other.m_pidfd;
        m_pid = other.m_pid;
        m_start = std::move(other.m_start);
        other.m_pidfd = -1;
        other.m_pid = 0;
    }
    return *this;
}

ProcessRef::~ProcessRef()
{
    if (m_pidfd >= 0)
        ::close(m_pidfd);
}

bool ProcessRef::alive() const
{
    if (m_pid <= 0)
        return false;
    if (m_pidfd >= 0) {
        // Signal 0 checks without sending: ESRCH once the process has been
        // collected, whatever has the number since.
        if (sendThroughPidfd(m_pidfd, 0) == 0)
            return true;
        if (errno != ENOSYS)
            return errno == EPERM;
    }
    return !m_start.isEmpty() && processStartTime(m_pid) == m_start;
}

bool ProcessRef::signalGroup(int signal) const
{
    // The delivery itself goes through the pidfd, so it
    // reaches this process (or the group it leads) and nothing that got its
    // number later; a number is never signalled. Without a pidfd (a kernel
    // before 5.3) nothing can bind the signal to this process, and nothing
    // is sent.
    if (m_pid <= 0 || m_pidfd < 0)
        return false;
    if (testing::beforeGroupSignal)
        testing::beforeGroupSignal();
    // The group whose id is this process's own pid (the kernel's struct
    // pid, not its number): the game and what it started, even after the
    // game itself has been collected. ESRCH: no process is in such a group
    // (it never led one, or all of it has ended).
    if (sendThroughPidfd(m_pidfd, signal, signalProcessGroup) == 0)
        return true;
    // EINVAL: a kernel before 6.9, without group delivery through a pidfd;
    // ESRCH: not a group leader after all. The process alone, through the
    // descriptor bound to it (ESRCH again once it has been collected).
    if (errno == EINVAL || errno == ESRCH)
        return sendThroughPidfd(m_pidfd, signal) == 0;
    return false;
}

} // namespace tavern::launch
