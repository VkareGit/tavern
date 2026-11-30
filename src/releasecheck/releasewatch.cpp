// SPDX-License-Identifier: GPL-3.0-or-later
// The release check over the download layer (releasewatch.h, which names
// the sources).
#include "releasewatch.h"

#include "downloader.h"
#include "fetch.h"
#include "netresult.h"
#include "version.h"

#include <QHostAddress>
#include <QLoggingCategory>

#include <algorithm>

Q_LOGGING_CATEGORY(lcRelease, "tavern.releasecheck")

namespace tavern::releasecheck {

ReleaseVersion runningVersion()
{
    static const ReleaseVersion running = [] {
        const auto parsed = parseVersion(QString::fromLatin1(tavern::version));
        if (!parsed)
            qFatal("tavern: the program's own version '%s' is not X.Y.Z", tavern::version);
        return *parsed;
    }();
    return running;
}

net::Settings checkNetwork()
{
    net::Settings settings;
    settings.parallel = 1;
    settings.connectTimeout = std::chrono::milliseconds(10'000);
    settings.stallTimeout = std::chrono::milliseconds(15'000);
    settings.retries = 1;
    settings.retryDelay = std::chrono::milliseconds(2'000);
    settings.maxRetryDelay = std::chrono::milliseconds(2'000);
    settings.maxBodyBytes = maxAnswerBytes;
    settings.maxMemoryBytes = maxAnswerBytes;
    settings.maxRedirects = 2;
    settings.userAgent = "Tavern/" + runningVersion().text().toLatin1();
    return settings;
}

bool apiBaseAllowed(const QUrl &base)
{
    if (!base.isValid() || base.host().isEmpty() || !base.userInfo().isEmpty())
        return false;
    if (base.scheme() == u"https")
        return true;
    if (base.scheme() != u"http")
        return false;
    if (base.host() == u"localhost")
        return true;
    const QHostAddress address(base.host());
    return !address.isNull() && address.isLoopback();
}

net::Request latestReleaseRequest(const ProjectAddress &project)
{
    net::Request request;
    request.path = latestReleasePath(project);
    request.maxBytes = maxAnswerBytes;
    return request;
}

Result<LatestRelease> readOutcome(const net::Outcome &outcome, const ProjectAddress &project)
{
    if (!outcome.ok()) {
        const ErrorKind kind = outcome.error == net::NetError::TooLarge ? ErrorKind::TooLarge : ErrorKind::Network;
        return makeError(kind, QStringLiteral("asking for the latest release: %1: %2").arg(net::nameOf(outcome.error), outcome.message));
    }
    return parseLatestRelease(outcome.body, project);
}

Result<LatestRelease> checkNow(const CheckSettings &settings)
{
    if (!apiBaseAllowed(settings.apiBase))
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("'%1' is not an https address").arg(settings.apiBase.toString().left(200)));
    net::Downloader downloader({settings.apiBase}, settings.network);
    return readOutcome(net::fetch(downloader, latestReleaseRequest(settings.project)), settings.project);
}

ReleaseWatch::ReleaseWatch(Options options, QObject *parent) : QObject(parent), m_options(std::move(options))
{
    if (m_options.recordPath.isEmpty())
        m_options.recordPath = defaultRecordPath();
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_timer, &QTimer::timeout, this, &ReleaseWatch::onTimer);
}

ReleaseWatch::~ReleaseWatch()
{
    // The Downloader is a child: deleting it drops a request in flight
    // without a signal.
}

QDateTime ReleaseWatch::now() const
{
    return (m_options.clock ? m_options.clock() : QDateTime::currentDateTimeUtc()).toUTC();
}

void ReleaseWatch::start()
{
    if (m_running)
        return;
    m_running = true;
    m_startedAt = std::chrono::steady_clock::now();
    QString why;
    m_record = loadCheckRecord(m_options.recordPath, &why);
    if (!why.isEmpty())
        qCInfo(lcRelease).noquote() << "starting without the last check's record:" << why;
    updateOffered();
    schedule();
}

void ReleaseWatch::setEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    if (!enabled && m_downloader) {
        // Dropped unanswered; the record stays as it was.
        delete m_downloader;
        m_downloader = nullptr;
    }
    schedule();
}

QUrl ReleaseWatch::offeredPage() const
{
    return m_offered ? releasePage(m_options.check.project, *m_offered) : QUrl();
}

void ReleaseWatch::dismiss()
{
    if (!m_offered)
        return;
    CheckRecord record = m_record;
    record.dismissed = m_offered;
    commit(record);
}

QDateTime ReleaseWatch::nextCheck() const
{
    if (!m_running)
        return {};
    return nextCheckDue(m_record, now());
}

void ReleaseWatch::schedule()
{
    m_timer.stop();
    if (!m_running || !m_enabled || m_downloader)
        return;
    using namespace std::chrono;
    const qint64 untilDue = std::max<qint64>(0, now().msecsTo(nextCheckDue(m_record, now())));
    const auto sinceStart = duration_cast<milliseconds>(steady_clock::now() - m_startedAt);
    const milliseconds untilStartDelay = std::max(milliseconds(0), m_options.startDelay - sinceStart);
    milliseconds wait = std::max(milliseconds(untilDue), untilStartDelay);
    wait = std::min(wait, m_options.longestSleep);
    m_timer.start(wait);
}

void ReleaseWatch::onTimer()
{
    if (!m_running || !m_enabled || m_downloader)
        return;
    using namespace std::chrono;
    // The clock is read again: the timer may have slept through a suspend,
    // or the time may have been changed meanwhile.
    if (now() < nextCheckDue(m_record, now()) || steady_clock::now() - m_startedAt < m_options.startDelay) {
        schedule();
        return;
    }
    if (m_busy && m_busy()) {
        m_timer.start(std::min(m_options.busyDelay, m_options.longestSleep));
        return;
    }
    begin();
}

void ReleaseWatch::begin()
{
    const CheckSettings &settings = m_options.check;
    ++m_started;
    if (!apiBaseAllowed(settings.apiBase)) {
        qCInfo(lcRelease).noquote() << "not asking" << settings.apiBase.toString() << "(not https)";
        commit(afterFailure(m_record, now()));
        emit checkFinished(false);
        return;
    }
    m_downloader = new net::Downloader({settings.apiBase}, settings.network, this);
    connect(m_downloader, &net::Downloader::finished, this, [this](net::RequestId, const net::Outcome &outcome) { finish(outcome); });
    m_downloader->enqueue(latestReleaseRequest(settings.project));
}

void ReleaseWatch::finish(const net::Outcome &outcome)
{
    m_downloader->deleteLater();
    m_downloader = nullptr;
    const auto answer = readOutcome(outcome, m_options.check.project);
    if (answer) {
        if (answer->version)
            qCInfo(lcRelease).noquote() << "the latest release is" << answer->version->text();
        else
            qCInfo(lcRelease).noquote() << "no release offered:" << answer->notOffered;
        commit(afterAnswer(m_record, *answer, now()));
    } else {
        qCInfo(lcRelease).noquote() << "the check failed, the next one waits longer:" << answer.error().message;
        commit(afterFailure(m_record, now()));
    }
    emit checkFinished(answer.ok());
}

void ReleaseWatch::commit(const CheckRecord &record)
{
    m_record = record;
    const QString error = saveCheckRecord(m_options.recordPath, record);
    if (!error.isEmpty())
        qCInfo(lcRelease).noquote() << "the check's record was not saved:" << error;
    updateOffered();
    schedule();
}

void ReleaseWatch::updateOffered()
{
    const auto offered = versionToOffer(m_record, m_options.running);
    if (offered == m_offered)
        return;
    m_offered = offered;
    emit offeredChanged();
}

} // namespace tavern::releasecheck
