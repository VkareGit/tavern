// SPDX-License-Identifier: GPL-3.0-or-later
// Written for task 32 from card doc-8 F2, F4, F8 and draft-20; see
// gameprocess.h.

#include "gameprocess.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>

#include <cerrno>
#include <csignal>

#include <sys/types.h>

namespace tavern::launch {

QString nameOf(ExitReport::Outcome outcome)
{
    switch (outcome) {
    case ExitReport::Outcome::Exited: return QStringLiteral("exited");
    case ExitReport::Outcome::FailedStart: return QStringLiteral("failed-start");
    case ExitReport::Outcome::Stopped: return QStringLiteral("stopped");
    }
    return QStringLiteral("unknown");
}

QString tailOfFile(const QString &path, int lines)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    constexpr qint64 window = 64 * 1024;
    const qint64 size = file.size();
    if (size > window && !file.seek(size - window))
        return {};
    QByteArray bytes = file.read(window);
    // Drop a partial first line when the read started mid-file.
    if (size > window) {
        const qsizetype newline = bytes.indexOf('\n');
        bytes = newline >= 0 ? bytes.sliced(newline + 1) : QByteArray();
    }
    QList<QByteArray> all = bytes.split('\n');
    while (!all.isEmpty() && all.last().trimmed().isEmpty())
        all.removeLast();
    const qsizetype first = std::max<qsizetype>(0, all.size() - lines);
    QStringList kept;
    for (qsizetype i = first; i < all.size(); ++i)
        kept.append(QString::fromUtf8(all[i]).trimmed());
    return kept.join(QLatin1Char('\n'));
}

GameProcess::GameProcess(LaunchSpec spec, QObject *parent) : QObject(parent), m_spec(std::move(spec))
{
    m_killTimer.setSingleShot(true);
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        if (!isRunning())
            return;
        m_killed = true;
        signalGroup(SIGKILL);
    });
    connect(&m_process, &QProcess::started, this, &GameProcess::onStarted);
    connect(&m_process, &QProcess::finished, this, &GameProcess::onFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &GameProcess::onError);
}

GameProcess::~GameProcess()
{
    // Never leave a game behind a destroyed handle: QProcess would kill only
    // the direct child, so the group is killed first.
    if (isRunning()) {
        signalGroup(SIGKILL);
        m_process.waitForFinished(5000);
    }
}

LaunchStatus GameProcess::start()
{
    if (m_started)
        return makeLaunchFailure(LaunchError::StartFailed, QStringLiteral("this game process was already started"));
    QFile log(m_spec.outputLog);
    if (!log.open(QIODevice::WriteOnly | QIODevice::Append))
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot open the output log %1: %2").arg(m_spec.outputLog, log.errorString()));
    log.close();

    m_process.setProgram(m_spec.program);
    m_process.setArguments(m_spec.arguments);
    m_process.setWorkingDirectory(m_spec.workingDirectory);
    m_process.setProcessEnvironment(m_spec.environment);
    m_process.setStandardInputFile(QProcess::nullDevice());
    m_process.setProcessChannelMode(QProcess::MergedChannels);
    m_process.setStandardOutputFile(m_spec.outputLog, QIODevice::Append);
    // A new session (see the header); the game gets default signal
    // dispositions and none of Tavern's file descriptors.
    m_process.setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession |
                                       QProcess::UnixProcessFlag::ResetSignalHandlers |
                                       QProcess::UnixProcessFlag::CloseFileDescriptors);
    m_started = true;
    m_startedAtMs = QDateTime::currentMSecsSinceEpoch();
    m_process.start(QIODevice::NotOpen);
    return {};
}

void GameProcess::stop(std::chrono::milliseconds grace)
{
    if (!isRunning())
        return;
    m_stopRequested = true;
    signalGroup(SIGTERM);
    m_killTimer.start(grace);
}

bool GameProcess::isRunning() const
{
    return m_process.state() == QProcess::Running;
}

qint64 GameProcess::processId() const
{
    return m_pid;
}

qint64 GameProcess::elapsedMs() const
{
    return m_clock.isValid() ? m_clock.elapsed() : 0;
}

void GameProcess::signalGroup(int signal)
{
    // The child called setsid, so it leads its own group; the reference
    // delivers to that group through its pidfd (processref.h), also after
    // QProcess has collected the child, when a prefix's children may be
    // left in it, and never to another group that got the number.
    if (m_ref)
        m_ref->signalGroup(signal);
}

void GameProcess::onStarted()
{
    m_clock.start();
    m_pid = m_process.processId();
    // Our own child: it cannot be collected (and its number reused) before
    // QProcess does, which happens later, on this thread.
    m_ref = ProcessRef::open(m_pid);
    emit started(m_pid);
}

void GameProcess::onFinished(int exitCode, QProcess::ExitStatus status)
{
    m_killTimer.stop();
    ExitReport report;
    report.runtimeMs = m_clock.isValid() ? m_clock.elapsed() : 0;
    // For a crash exit QProcess reports the signal number as the exit code.
    if (status == QProcess::CrashExit) {
        report.signal = exitCode;
        report.exitCode = 0;
    } else {
        report.exitCode = exitCode;
    }
    report.killed = m_killed;
    if (m_stopRequested) {
        report.outcome = ExitReport::Outcome::Stopped;
        // Children of a prefix may outlive the process Tavern started.
        signalGroup(SIGKILL);
    } else if (report.runtimeMs < m_earlyExitMs) {
        report.outcome = ExitReport::Outcome::FailedStart;
    }
    report.playerLog = m_spec.playerLog;
    report.outputLog = m_spec.outputLog;
    if (report.outcome == ExitReport::Outcome::FailedStart) {
        // A Player.log older than this start belongs to an earlier run.
        const QFileInfo info(m_spec.playerLog);
        if (info.exists() && info.lastModified().toMSecsSinceEpoch() + 1000 >= m_startedAtMs)
            report.playerLogTail = tailOfFile(m_spec.playerLog);
        report.outputTail = tailOfFile(m_spec.outputLog);
    }
    emit finished(report);
}

void GameProcess::onError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart)
        return;
    emit failedToStart(makeLaunchFailure(LaunchError::StartFailed,
                                         QStringLiteral("cannot start %1: %2").arg(m_spec.program, m_process.errorString())));
}

} // namespace tavern::launch
