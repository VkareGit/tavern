// SPDX-License-Identifier: GPL-3.0-or-later
// Written for draft DRAFT-51; see processref.h. pidfd_open(2) and
// pidfd_send_signal(2): https://man7.org/linux/man-pages/man2/pidfd_open.2.html
// and https://man7.org/linux/man-pages/man2/pidfd_send_signal.2.html;
// /proc/<pid>/stat field 22: https://man7.org/linux/man-pages/man5/proc_pid_stat.5.html

#include "processref.h"

#include <QFile>

#include <cerrno>
#include <csignal>

#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

namespace tavern::launch {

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

int sendThroughPidfd(int pidfd, int signal)
{
#ifdef SYS_pidfd_send_signal
    return int(::syscall(SYS_pidfd_send_signal, pidfd, signal, nullptr, 0));
#else
    static_cast<void>(pidfd);
    static_cast<void>(signal);
    errno = ENOSYS;
    return -1;
#endif
}

// Some process has the number now (kill(2) with signal 0; EPERM is a
// process of another user, which also has it).
bool numberTaken(qint64 pid)
{
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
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
    if (m_pid <= 0)
        return false;
    const bool running = alive();
    if (!running && numberTaken(m_pid))
        return false;
    if (::kill(-pid_t(m_pid), signal) == 0)
        return true;
    // Not a group leader after all (a process that did not call setsid):
    // the process alone, through the descriptor bound to it.
    return running && m_pidfd >= 0 && sendThroughPidfd(m_pidfd, signal) == 0;
}

} // namespace tavern::launch
