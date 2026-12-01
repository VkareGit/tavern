// SPDX-License-Identifier: GPL-3.0-or-later
#include "downloader.h"

#include "contentrange.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <utility>

namespace tavern::net {

BodySink::~BodySink() = default;

bool BodySink::resume(qint64)
{
    return false;
}

namespace {

// Timers belong to a request that may end inside the timer's own timeout
// signal, so they are never deleted directly: stopped, cut off and left to
// the event loop (or to the Downloader, their parent, if it goes first).
struct TimerDeleter {
    void operator()(QTimer *timer) const
    {
        timer->stop();
        QObject::disconnect(timer, nullptr, nullptr, nullptr);
        timer->deleteLater();
    }
};
using TimerPtr = std::unique_ptr<QTimer, TimerDeleter>;

// Qt reads from the socket in its own thread and buffers for us; this bounds
// that buffer, so a server faster than the disk cannot fill memory.
constexpr qint64 readBufferBytes = 1024 * 1024;

QString bytes(qint64 count) { return QString::number(count) + QLatin1String(" bytes"); }

QString millis(std::chrono::milliseconds duration) { return QString::number(duration.count()) + QLatin1String(" ms"); }

// The speed floor's clock: at least 30 ticks per window, so the window it
// judges is at most a thirtieth longer than set, and at most one a second.
std::chrono::milliseconds speedTick(std::chrono::milliseconds window)
{
    return std::clamp(window / 30, std::chrono::milliseconds(20), std::chrono::milliseconds(1000));
}

void requireOwnThread(const QObject *object)
{
    // Every member touches Qt network objects that belong to this thread;
    // calling from another one is a programming error, not a network one.
    if (object->thread() != QThread::currentThread())
        qFatal("tavern::net::Downloader used from a thread it does not live in");
}

} // namespace

struct Downloader::Attempt {
    int mirror = -1;
    QUrl url;
    QNetworkReply *reply = nullptr;
    TimerPtr connectTimer;
    TimerPtr stallTimer;
    // The byte of the body this attempt starts at: 0, or what an earlier
    // attempt kept when this one resumes.
    qint64 start = 0;
    // The exact body length the request must deliver in all (not only this
    // attempt), or -1 if only the cap bounds it (no range, no expected size,
    // no Content-Length).
    qint64 expected = -1;
    bool headersChecked = false;
    int httpStatus = 0;
    // The attempt failed because the connection broke, not because of what
    // the server sent: the bytes kept so far are good and may be resumed.
    bool cut = false;
    QElapsedTimer sinceProgress;
    // The speed floor's samples (Downloader clock ms, body bytes), oldest
    // first, taken from the headers on.
    std::deque<std::pair<qint64, qint64>> samples;
};

struct Downloader::Job {
    RequestId id = 0;
    Request request;
    qint64 cap = 0;
    int attempts = 0;
    int retriesUsed = 0;
    // Mirrors that gave an answer this request cannot use (NextHost).
    QSet<int> excluded;
    QStringList history;
    TimerPtr retryTimer;
    std::unique_ptr<Attempt> attempt;
    Slot *slot = nullptr;
    NetError lastError = NetError::None;
    QString lastMessage;
    QUrl lastUrl;
    int lastStatus = 0;

    // The body as kept so far: by the attempt in flight, or, between a
    // broken attempt and the one that resumes it, what that one continues.
    std::unique_ptr<QSaveFile> file;
    QByteArray memory;
    QCryptographicHash md5{QCryptographicHash::Md5};
    // The request's sink has begun the body and not ended or aborted it.
    bool sinkActive = false;
    qint64 received = 0;
    // What is known of the object, from the attempt that started the body
    // kept: the body's whole length (-1 unknown), the object's complete
    // length (Content-Range, or Content-Length of a 200; -1 unknown), and
    // its validators.
    qint64 length = -1;
    qint64 complete = -1;
    QByteArray etag;
    int etagMirror = -1;
    QByteArray lastModified;
    // The next attempt continues the body kept.
    bool resumeNext = false;
    // A resumed answer was not the rest of the same object: from now on
    // every attempt starts from the first byte.
    bool resumeOff = false;
};

// One request at a time per slot, each with its own access manager: Qt
// queues requests to one host beyond six connections per manager, and a
// request waiting in that hidden queue would run out its connect timer
// without ever having tried to connect.
struct Downloader::Slot {
    QNetworkAccessManager *manager = nullptr;
    RequestId job = 0;
};

Downloader::Downloader(QList<QUrl> mirrors, Settings settings, QObject *parent)
    : QObject(parent), m_settings(settings), m_mirrors(std::move(mirrors))
{
    m_settings.parallel = std::max(1, m_settings.parallel);
    m_settings.retries = std::max(0, m_settings.retries);
    m_settings.maxRedirects = std::max(0, m_settings.maxRedirects);
    m_settings.retryJitter = std::clamp(m_settings.retryJitter, 0.0, 0.9);
    m_settings.minLineSpeed = std::clamp<qint64>(m_settings.minLineSpeed, 0, qint64(1) << 40);
    m_settings.minSpeedWindow = std::max(m_settings.minSpeedWindow, std::chrono::milliseconds(0));
    m_settings.resumeMinBytes = std::max<qint64>(0, m_settings.resumeMinBytes);
    for (int i = 0; i < m_settings.parallel; ++i) {
        auto slot = std::make_unique<Slot>();
        slot->manager = new QNetworkAccessManager(this);
        m_slots.push_back(std::move(slot));
    }
    m_clock.start();
    m_speedTimer = new QTimer(this);
    m_speedTimer->setInterval(speedTick(m_settings.minSpeedWindow));
    connect(m_speedTimer, &QTimer::timeout, this, &Downloader::onSpeedTick);
}

Downloader::~Downloader()
{
    // Abort without signals: whoever deletes the Downloader is no longer
    // listening.
    for (auto &[id, job] : m_jobs)
        discardAttempt(*job);
    m_jobs.clear();
}

Downloader::Job *Downloader::job(RequestId id)
{
    const auto it = m_jobs.find(id);
    return it == m_jobs.end() ? nullptr : it->second.get();
}

RequestId Downloader::enqueue(Request request)
{
    requireOwnThread(this);
    const RequestId id = m_nextId++;
    auto job = std::make_unique<Job>();
    job->id = id;

    // Everything that can be decided before sending is decided here, so a
    // request that could never succeed costs no connection.
    QString problem;
    const bool inMemory = request.destination.isEmpty() && !request.sink;
    const qint64 memoryCap = inMemory ? m_settings.maxMemoryBytes : std::numeric_limits<qint64>::max();
    qint64 cap = request.maxBytes > 0 ? std::min(request.maxBytes, m_settings.maxBodyBytes) : m_settings.maxBodyBytes;
    cap = std::min(cap, memoryCap);
    if (m_mirrors.size() == 0)
        problem = QStringLiteral("no mirror to download from");
    for (int i = 0; problem.isEmpty() && i < m_mirrors.size(); ++i) {
        const QUrl &base = m_mirrors.base(i);
        const QString scheme = base.scheme();
        if (!base.isValid() || base.host().isEmpty() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")))
            problem = QStringLiteral("mirror '%1' is not an http(s) URL with a host").arg(base.toString());
    }
    QString path = request.path;
    while (path.startsWith(QLatin1Char('/')))
        path.remove(0, 1);
    if (problem.isEmpty() && path.isEmpty())
        problem = QStringLiteral("empty path");
    if (problem.isEmpty() && request.sink && !request.destination.isEmpty())
        problem = QStringLiteral("a request has either a sink or a destination file, not both");
    if (problem.isEmpty() && request.maxBytes < 0)
        problem = QStringLiteral("negative maxBytes");
    if (problem.isEmpty() && request.range) {
        const ByteRange &range = *request.range;
        if (range.offset < 0 || range.length <= 0 || range.offset > std::numeric_limits<qint64>::max() - range.length)
            problem = QStringLiteral("byte range %1+%2 is empty or out of bounds").arg(range.offset).arg(range.length);
        else if (request.expectedSize)
            problem = QStringLiteral("a range request cannot also have an expected size");
        else if (range.length > cap)
            problem = QStringLiteral("byte range of %1 is above the cap of %2%3")
                          .arg(bytes(range.length), bytes(cap),
                               inMemory ? QStringLiteral("; stream it to a file") : QString());
    }
    if (problem.isEmpty() && request.expectedSize) {
        if (*request.expectedSize < 0)
            problem = QStringLiteral("negative expected size");
        else if (*request.expectedSize > cap)
            problem = QStringLiteral("expected size of %1 is above the cap of %2%3")
                          .arg(bytes(*request.expectedSize), bytes(cap),
                               inMemory ? QStringLiteral("; stream it to a file") : QString());
    }
    request.path = path;
    job->request = std::move(request);
    job->cap = cap;
    m_jobs.emplace(id, std::move(job));

    if (!problem.isEmpty()) {
        Outcome outcome;
        outcome.error = NetError::InvalidRequest;
        outcome.message = problem;
        finishLater(id, std::move(outcome));
        return id;
    }
    m_queue.push_back(id);
    schedulePump();
    return id;
}

bool Downloader::cancel(RequestId id)
{
    requireOwnThread(this);
    Job *j = job(id);
    if (!j)
        return false;
    Outcome outcome = failureOutcome(*j);
    outcome.error = NetError::Cancelled;
    outcome.message = QStringLiteral("cancelled after %1 attempt(s)").arg(j->attempts);
    finishLater(id, std::move(outcome));
    return true;
}

void Downloader::cancelAll()
{
    requireOwnThread(this);
    std::vector<RequestId> ids;
    for (const auto &[id, job] : m_jobs)
        ids.push_back(id);
    for (RequestId id : ids)
        cancel(id);
}

void Downloader::schedulePump()
{
    // Requests start from the event loop, never from inside enqueue() or a
    // finished() handler, so no signal is ever emitted into a caller that is
    // still in the middle of a call into us.
    if (m_pumpScheduled)
        return;
    m_pumpScheduled = true;
    QMetaObject::invokeMethod(this, &Downloader::pump, Qt::QueuedConnection);
}

void Downloader::pump()
{
    m_pumpScheduled = false;
    while (!m_queue.empty()) {
        const auto free = std::find_if(m_slots.begin(), m_slots.end(), [](const auto &slot) { return slot->job == 0; });
        if (free == m_slots.end())
            return;
        const RequestId id = m_queue.front();
        m_queue.pop_front();
        if (Job *j = job(id))
            startAttempt(*j, **free);
    }
}

void Downloader::dropBody(Job &job)
{
    if (job.file) {
        job.file->cancelWriting();
        job.file.reset();
    }
    job.memory = QByteArray();
    job.md5.reset();
    if (job.sinkActive) {
        job.sinkActive = false;
        job.request.sink->abort();
    }
    job.received = 0;
    job.length = -1;
    job.complete = -1;
    job.etag.clear();
    job.etagMirror = -1;
    job.lastModified.clear();
    job.resumeNext = false;
}

NetError Downloader::startBody(Job &job, QString &message)
{
    dropBody(job);
    if (!job.request.destination.isEmpty()) {
        job.file = std::make_unique<QSaveFile>(job.request.destination);
        if (!job.file->open(QIODevice::WriteOnly)) {
            message = QStringLiteral("cannot open %1: %2").arg(job.request.destination, job.file->errorString());
            job.file.reset();
            return NetError::FileError;
        }
    }
    if (job.request.sink) {
        const NetError begun = job.request.sink->begin(message);
        if (begun != NetError::None)
            return begun;
        job.sinkActive = true;
    }
    return NetError::None;
}

void Downloader::startAttempt(Job &job, Slot &slot)
{
    const int mirror = m_mirrors.best(job.excluded);
    if (mirror < 0) {
        finishJob(job.id, failureOutcome(job));
        return;
    }
    ++job.attempts;
    job.slot = &slot;
    slot.job = job.id;
    job.attempt = std::make_unique<Attempt>();
    Attempt &a = *job.attempt;
    a.mirror = mirror;
    QString base = m_mirrors.base(mirror).toString(QUrl::FullyEncoded);
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    a.url = QUrl(base + QLatin1Char('/') + job.request.path, QUrl::StrictMode);
    if (!a.url.isValid()) {
        failAttempt(job, NetError::InvalidRequest, QStringLiteral("'%1' is not a valid URL").arg(base + QLatin1Char('/') + job.request.path));
        return;
    }

    // The body: the rest of what a broken attempt kept, or from its first
    // byte. A strong ETag is asked of the host that gave it; a Last-Modified
    // of any (the CDN hosts serve one origin's dates). Without either only
    // a body that is proven whole anyway is resumed.
    bool resume = job.resumeNext && !job.resumeOff && job.received > 0;
    job.resumeNext = false;
    QByteArray ifRange;
    if (resume) {
        if (!job.etag.isEmpty() && job.etagMirror == mirror)
            ifRange = job.etag;
        else if (!job.lastModified.isEmpty())
            ifRange = job.lastModified;
        const bool proven = job.request.expectedMd5.has_value() || job.request.sink != nullptr;
        if (ifRange.isEmpty() && !proven)
            resume = false;
        else if (job.request.sink && !job.request.sink->resume(job.received))
            resume = false;
    }
    if (resume) {
        a.start = job.received;
    } else {
        ifRange.clear();
        QString message;
        const NetError begun = startBody(job, message);
        if (begun != NetError::None) {
            failAttempt(job, begun, message);
            return;
        }
    }

    QNetworkRequest request(a.url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, m_settings.redirectAllowed ? QNetworkRequest::UserVerifiedRedirectPolicy
                                                                                               : QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(m_settings.maxRedirects);
    // Plain HTTP/1.1: the CDN speaks it (every recorded response), and one connection per
    // request keeps the timers' meaning simple.
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    // Qt's own transfer timeout would end the reply as "cancelled", which we
    // could not tell from the user's cancel; our timers do that job.
    request.setTransferTimeout(std::chrono::milliseconds(0));
    // Without this Qt asks for gzip and inflates the body itself, so the
    // byte counts, ranges and MD5 would be of something else than what the
    // server stores.
    request.setRawHeader("Accept-Encoding", "identity");
    request.setRawHeader("User-Agent", m_settings.userAgent);
    // Without this Qt sends the system's languages; no server Tavern talks
    // to chooses its answer by language, so they are not told.
    request.setRawHeader("Accept-Language", "en");
    if (job.request.range || a.start > 0) {
        // A resumed range of an archive range starts inside it and ends
        // where it ends; a resumed whole object ends at its last byte.
        const qint64 first = (job.request.range ? job.request.range->offset : 0) + a.start;
        const qint64 last = job.request.range ? job.request.range->offset + job.request.range->length - 1 : job.length - 1;
        request.setRawHeader("Range", "bytes=" + QByteArray::number(first) + '-' + QByteArray::number(last));
        if (!ifRange.isEmpty())
            request.setRawHeader("If-Range", ifRange);
    }

    const RequestId id = job.id;
    auto makeTimer = [this](std::chrono::milliseconds interval) {
        TimerPtr timer(new QTimer(this));
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
        timer->setInterval(interval);
        return timer;
    };
    a.connectTimer = makeTimer(m_settings.connectTimeout);
    a.stallTimer = makeTimer(m_settings.stallTimeout);
    connect(a.connectTimer.get(), &QTimer::timeout, this, [this, id] {
        if (Job *j = this->job(id); j && j->attempt)
            failAttempt(*j, NetError::Timeout,
                        QStringLiteral("no connection within %1").arg(millis(m_settings.connectTimeout)));
    });
    connect(a.stallTimer.get(), &QTimer::timeout, this, [this, id] {
        if (Job *j = this->job(id); j && j->attempt) {
            j->attempt->cut = j->attempt->headersChecked;
            failAttempt(*j, NetError::Stalled,
                        QStringLiteral("no data for %1 after %2").arg(millis(m_settings.stallTimeout), bytes(j->received)));
        }
    });

    a.reply = slot.manager->get(request);
    a.reply->setReadBufferSize(readBufferBytes);
    connect(a.reply, &QNetworkReply::requestSent, this, [this, id] {
        if (Job *j = this->job(id); j && j->attempt) {
            j->attempt->connectTimer->stop();
            j->attempt->stallTimer->start();
        }
    });
    // A redirect means a new connection, possibly to another host. With
    // redirectAllowed the address is judged first (and never from https to
    // http): Qt's UserVerifiedRedirectPolicy follows it only after
    // redirectAllowed() is emitted (QNetworkReply documentation).
    connect(a.reply, &QNetworkReply::redirected, this, [this, id](const QUrl &to) {
        Job *j = this->job(id);
        if (!j || !j->attempt)
            return;
        if (m_settings.redirectAllowed) {
            const QUrl target = j->attempt->url.resolved(to);
            const bool lessSafe = j->attempt->url.scheme() == QLatin1String("https") && target.scheme() != QLatin1String("https");
            if (lessSafe || !m_settings.redirectAllowed(target)) {
                failAttempt(*j, NetError::HttpError,
                            QStringLiteral("redirected to %1, which is not allowed").arg(target.toString(QUrl::RemoveQuery | QUrl::RemoveUserInfo).left(200)));
                return;
            }
            emit j->attempt->reply->redirectAllowed();
        }
        j->attempt->stallTimer->stop();
        j->attempt->connectTimer->start();
    });
    connect(a.reply, &QNetworkReply::metaDataChanged, this, [this, id] { onMetaData(id); });
    connect(a.reply, &QNetworkReply::readyRead, this, [this, id] { onReadyRead(id); });
    connect(a.reply, &QNetworkReply::finished, this, [this, id] { onReplyFinished(id); });
    a.sinceProgress.start();
    a.connectTimer->start();
}

void Downloader::onMetaData(RequestId id)
{
    Job *j = job(id);
    if (!j || !j->attempt)
        return;
    j->attempt->connectTimer->stop();
    j->attempt->stallTimer->start();
    if (!j->attempt->headersChecked)
        (void)checkHeaders(*j);
}

void Downloader::onReadyRead(RequestId id)
{
    Job *j = job(id);
    if (!j || !j->attempt)
        return;
    Attempt &a = *j->attempt;
    a.connectTimer->stop();
    a.stallTimer->start();
    if (!a.headersChecked && !checkHeaders(*j))
        return;
    // Nothing is read before the status and lengths are known to be right,
    // so the body of a 404 or of an ignored range is never stored.
    if (!a.headersChecked || !readBody(*j))
        return;
    reportProgress(*j, false);
}

bool Downloader::checkHeaders(Job &job)
{
    Attempt &a = *job.attempt;
    QNetworkReply *reply = a.reply;
    const QVariant statusAttribute = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    if (!statusAttribute.isValid())
        return true;
    const int status = statusAttribute.toInt();
    // Qt follows redirects itself; a 3xx it does not follow is judged when
    // the reply finishes.
    if (status >= 300 && status < 400)
        return true;
    a.headersChecked = true;
    a.httpStatus = status;
    const bool rangedRequest = job.request.range.has_value();
    const bool resumed = a.start > 0;
    const QString answered = QStringLiteral("answered %1").arg(status);

    if (status == 404 || status == 410)
        return failAttempt(job, NetError::NotFound, answered), false;
    if (status == 416 && resumed)
        return restartFromZero(job, answered + QStringLiteral(" to the rest of the body")), false;
    if (status == 416)
        return failAttempt(job, NetError::RangeNotSatisfied, answered + QStringLiteral(" (range not satisfiable)")), false;
    if (status >= 500 || status == 408 || status == 429)
        return failAttempt(job, NetError::ServerError, answered), false;
    if (status == 200 && resumed && !rangedRequest) {
        // The server ignored the Range, or If-Range found another object:
        // this is the whole object again, so the body starts again with it.
        job.history.append(QStringLiteral("attempt %1: %2: answered 200 to the rest of the body; starting again from byte 0")
                               .arg(job.attempts)
                               .arg(a.url.toDisplayString()));
        QString message;
        const NetError begun = startBody(job, message);
        if (begun != NetError::None)
            return failAttempt(job, begun, message), false;
        a.start = 0;
    }
    const bool asked = rangedRequest || a.start > 0;
    if (asked && status == 200) {
        if (resumed)
            return restartFromZero(job, QStringLiteral("answered 200 with the whole object to the rest of the range")), false;
        // Reading on would mean receiving the whole archive (hundreds of MB)
        // to keep a few KB of it; give up at the headers instead and let
        // another mirror serve the range.
        return failAttempt(job, NetError::RangeNotSatisfied,
                           QStringLiteral("ignored the Range header and answered 200 with the whole object")),
               false;
    }
    if (!asked && status == 206)
        return failAttempt(job, NetError::BadResponse, QStringLiteral("answered 206 to a request without a range")), false;
    if (status != (asked ? 206 : 200))
        return failAttempt(job, NetError::HttpError, answered), false;

    const QByteArray encoding = reply->rawHeader("Content-Encoding").trimmed();
    if (!encoding.isEmpty() && encoding.compare("identity", Qt::CaseInsensitive) != 0)
        return failAttempt(job, NetError::BadResponse,
                           QStringLiteral("sent a body with Content-Encoding '%1'").arg(QString::fromLatin1(encoding))),
               false;

    std::optional<qint64> contentLength;
    if (reply->hasRawHeader("Content-Length")) {
        const QByteArray text = reply->rawHeader("Content-Length").trimmed();
        contentLength = parseContentLength(text);
        if (!contentLength)
            return failAttempt(job, NetError::BadResponse,
                               QStringLiteral("sent an unreadable Content-Length '%1'").arg(QString::fromLatin1(text.left(40)))),
                   false;
    }

    // The rest of a body must come from the same object as its start: a
    // validator that changed means it did not, whatever the range says.
    const QByteArray etag = reply->rawHeader("ETag").trimmed();
    const QByteArray lastModified = reply->rawHeader("Last-Modified").trimmed();
    if (a.start > 0) {
        if (!etag.isEmpty() && !job.etag.isEmpty() && job.etagMirror == a.mirror && etag != job.etag)
            return restartFromZero(job, QStringLiteral("sent ETag %1 for the rest of a body that began with %2")
                                            .arg(QString::fromLatin1(etag.left(80)), QString::fromLatin1(job.etag))),
                   false;
        if (!lastModified.isEmpty() && !job.lastModified.isEmpty() && lastModified != job.lastModified)
            return restartFromZero(job, QStringLiteral("sent Last-Modified %1 for the rest of a body that began with %2")
                                            .arg(QString::fromLatin1(lastModified.left(80)), QString::fromLatin1(job.lastModified))),
                   false;
    }

    if (asked) {
        const qint64 wantFirst = (rangedRequest ? job.request.range->offset : 0) + a.start;
        const qint64 wantLast = rangedRequest ? job.request.range->offset + job.request.range->length - 1 : job.length - 1;
        const QByteArray text = reply->rawHeader("Content-Range").trimmed();
        const auto got = parseContentRange(text);
        // A resumed answer must also name the object's length it named
        // before, when both are known.
        const bool sameObject = a.start == 0 || !got || job.complete < 0 || got->complete < 0 || got->complete == job.complete;
        if (!got || got->first != wantFirst || got->last != wantLast || !sameObject) {
            const QString message = QStringLiteral("sent Content-Range '%1' for bytes %2-%3%4")
                                        .arg(QString::fromLatin1(text.left(80)))
                                        .arg(wantFirst)
                                        .arg(wantLast)
                                        .arg(job.complete >= 0 && a.start > 0 ? QStringLiteral("/%1").arg(job.complete) : QString());
            if (a.start > 0)
                return restartFromZero(job, message), false;
            return failAttempt(job, NetError::RangeNotSatisfied, message), false;
        }
        const qint64 wantLength = wantLast - wantFirst + 1;
        if (contentLength && *contentLength != wantLength) {
            const QString message = QStringLiteral("announced %1 for a range of %2").arg(bytes(*contentLength), bytes(wantLength));
            if (a.start > 0)
                return restartFromZero(job, message), false;
            return failAttempt(job, NetError::LengthMismatch, message), false;
        }
        a.expected = rangedRequest ? job.request.range->length : job.length;
        if (a.start == 0)
            job.complete = got->complete;
    } else {
        if (contentLength && *contentLength > job.cap)
            return failAttempt(job, NetError::TooLarge,
                               QStringLiteral("announced %1, above the cap of %2").arg(bytes(*contentLength), bytes(job.cap))),
                   false;
        if (job.request.expectedSize) {
            if (contentLength && *contentLength != *job.request.expectedSize)
                return failAttempt(job, NetError::LengthMismatch,
                                   QStringLiteral("announced %1, expected %2").arg(bytes(*contentLength), bytes(*job.request.expectedSize))),
                       false;
            a.expected = *job.request.expectedSize;
        } else if (contentLength) {
            a.expected = *contentLength;
        }
        job.complete = contentLength ? *contentLength : -1;
    }
    if (a.start == 0) {
        // What the body kept from now on is, for a later resume.
        job.length = a.expected;
        job.etag = isStrongEntityTag(etag) ? etag : QByteArray();
        job.etagMirror = a.mirror;
        job.lastModified = isStrongLastModified(lastModified, reply->rawHeader("Date").trimmed()) ? lastModified : QByteArray();
        if (!job.file && !job.sinkActive && a.expected > 0)
            job.memory.reserve(qsizetype(a.expected));
    }
    // The speed floor judges the body from here on.
    if (m_settings.minLineSpeed > 0 && m_settings.minSpeedWindow.count() > 0 && !m_speedTimer->isActive()) {
        m_lastTick = m_clock.elapsed();
        m_speedTimer->start();
    }
    return true;
}

bool Downloader::readBody(Job &job)
{
    Attempt &a = *job.attempt;
    constexpr qint64 chunkBytes = 256 * 1024;
    while (a.reply->bytesAvailable() > 0) {
        const QByteArray chunk = a.reply->read(std::min(a.reply->bytesAvailable(), chunkBytes));
        if (chunk.isEmpty())
            break;
        const qint64 size = chunk.size();
        // Checked before storing, so neither memory nor the file ever holds
        // a byte past the limit.
        if (a.expected >= 0 && job.received + size > a.expected)
            return failAttempt(job, NetError::LengthMismatch,
                               QStringLiteral("sent more than the %1 expected").arg(bytes(a.expected))),
                   false;
        if (job.received + size > job.cap)
            return failAttempt(job, NetError::TooLarge,
                               QStringLiteral("sent more than the cap of %1").arg(bytes(job.cap))),
                   false;
        if (job.file) {
            if (job.file->write(chunk) != size)
                return failAttempt(job, NetError::FileError,
                                   QStringLiteral("cannot write %1: %2").arg(job.request.destination, job.file->errorString())),
                       false;
        } else if (job.sinkActive) {
            QString message;
            const NetError written = job.request.sink->write(chunk, message);
            if (written != NetError::None)
                return failAttempt(job, written, message), false;
        } else {
            job.memory.append(chunk);
        }
        if (job.request.expectedMd5)
            job.md5.addData(chunk);
        job.received += size;
    }
    return true;
}

void Downloader::reportProgress(Job &job, bool force)
{
    Attempt &a = *job.attempt;
    if (!force && a.sinceProgress.elapsed() < m_settings.progressInterval.count())
        return;
    a.sinceProgress.restart();
    // Last statement: a slot may cancel the request from here.
    emit progress(job.id, job.received, a.expected);
}

void Downloader::onSpeedTick()
{
    const qint64 now = m_clock.elapsed();
    const qint64 tick = m_speedTimer->interval();
    // A tick much later than due means this thread was busy (a slow disk,
    // a long callback): what did not arrive meanwhile is not the servers'
    // fault, so every window starts again.
    const bool late = m_lastTick >= 0 && now - m_lastTick > tick + std::max<qint64>(tick, 500);
    m_lastTick = now;
    const qint64 window = m_settings.minSpeedWindow.count();
    const qint64 floor = m_settings.minLineSpeed / std::max(m_settings.parallel, 8);
    struct Slow {
        RequestId id;
        QString message;
    };
    std::vector<Slow> slow;
    bool judging = false;
    for (auto &[id, job] : m_jobs) {
        if (!job->attempt || !job->attempt->headersChecked || !job->attempt->reply)
            continue;
        judging = true;
        Attempt &a = *job->attempt;
        if (late)
            a.samples.clear();
        // Bytes Qt holds for us count as arrived.
        const qint64 have = job->received + a.reply->bytesAvailable();
        a.samples.emplace_back(now, have);
        while (a.samples.size() >= 2 && a.samples[1].first <= now - window)
            a.samples.pop_front();
        const auto [since, had] = a.samples.front();
        const qint64 span = now - since;
        if (span < window)
            continue;
        qint64 need = floor * span / 1000;
        if (a.expected >= 0)
            need = std::min(need, a.expected - had);
        if (have - had < need)
            slow.push_back({id, QStringLiteral("%1 in the last %2, below the floor of %3 bytes/s (%4 needed)")
                                    .arg(bytes(have - had), millis(std::chrono::milliseconds(span)))
                                    .arg(floor)
                                    .arg(bytes(need))});
    }
    if (!judging) {
        m_speedTimer->stop();
        m_lastTick = -1;
    }
    for (const Slow &s : slow)
        if (Job *j = job(s.id); j && j->attempt) {
            j->attempt->cut = true;
            failAttempt(*j, NetError::TooSlow, s.message);
        }
}

void Downloader::onReplyFinished(RequestId id)
{
    Job *j = job(id);
    if (!j || !j->attempt)
        return;
    Attempt &a = *j->attempt;
    if (!a.headersChecked && !checkHeaders(*j))
        return;
    if (a.headersChecked && !readBody(*j))
        return;

    const QNetworkReply::NetworkError error = a.reply->error();
    if (error != QNetworkReply::NoError) {
        const QString qtSays = a.reply->errorString();
        if (error == QNetworkReply::TooManyRedirectsError || error == QNetworkReply::InsecureRedirectError)
            return failAttempt(*j, NetError::HttpError, qtSays);
        // From here the connection broke after the headers were right: the
        // bytes kept are good.
        a.cut = a.headersChecked;
        if (a.headersChecked && a.expected >= 0 && j->received < a.expected)
            return failAttempt(*j, NetError::LengthMismatch,
                               QStringLiteral("connection ended after %1 of %2 (%3)").arg(bytes(j->received), bytes(a.expected), qtSays));
        if (error == QNetworkReply::TimeoutError)
            return failAttempt(*j, a.headersChecked ? NetError::Stalled : NetError::Timeout, qtSays);
        return failAttempt(*j, NetError::Network, qtSays);
    }
    if (!a.headersChecked) {
        const QVariant status = a.reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        if (status.isValid())
            return failAttempt(*j, NetError::HttpError, QStringLiteral("answered %1 and the redirect was not followed").arg(status.toInt()));
        return failAttempt(*j, NetError::BadResponse, QStringLiteral("finished without an HTTP status"));
    }
    if (a.expected >= 0 && j->received != a.expected) {
        // Fewer bytes than announced on a clean close: cut short, too.
        a.cut = true;
        return failAttempt(*j, NetError::LengthMismatch,
                           QStringLiteral("sent %1 of %2").arg(bytes(j->received), bytes(a.expected)));
    }
    if (j->request.expectedMd5) {
        const QByteArray digest = j->md5.result();
        const Md5 &want = *j->request.expectedMd5;
        if (digest.size() != qsizetype(want.size()) || !std::equal(want.begin(), want.end(), digest.begin(),
                                                                    [](quint8 w, char d) { return w == quint8(d); }))
            return failAttempt(*j, NetError::Mismatch, QStringLiteral("body MD5 is %1").arg(QString::fromLatin1(digest.toHex())));
    }
    succeed(*j);
}

void Downloader::succeed(Job &job)
{
    Attempt &a = *job.attempt;
    if (job.file) {
        if (!job.file->commit())
            return failAttempt(job, NetError::FileError,
                               QStringLiteral("cannot finish %1: %2").arg(job.request.destination, job.file->errorString()));
        job.file.reset();
    }
    if (job.sinkActive) {
        QString message;
        const NetError ended = job.request.sink->end(message);
        if (ended != NetError::None)
            return failAttempt(job, ended, message);
        job.sinkActive = false;
    }
    Outcome outcome;
    outcome.url = a.url;
    outcome.httpStatus = a.httpStatus;
    outcome.size = job.received;
    outcome.attempts = job.attempts;
    outcome.history = job.history;
    if (job.request.destination.isEmpty() && !job.request.sink)
        outcome.body = std::move(job.memory);
    const RequestId id = job.id;
    const qint64 received = job.received;
    // The final progress is sent once the request is no longer ours to
    // touch: finishJob() emits it first, so a listener sees 100% before the
    // result.
    emit progress(id, received, received);
    if (this->job(id))
        finishJob(id, std::move(outcome));
}

void Downloader::discardAttempt(Job &job, bool keepBody)
{
    if (job.attempt) {
        Attempt &a = *job.attempt;
        if (a.reply) {
            // Disconnected first: abort() emits finished() synchronously, and
            // this attempt is already decided.
            QObject::disconnect(a.reply, nullptr, this, nullptr);
            a.reply->abort();
            a.reply->deleteLater();
            a.reply = nullptr;
        }
        job.attempt.reset();
    }
    if (!keepBody)
        dropBody(job);
    if (job.slot) {
        job.slot->job = 0;
        job.slot = nullptr;
    }
}

bool Downloader::worthResuming(const Job &job, NetError kind) const
{
    return job.attempt && job.attempt->cut && job.attempt->headersChecked && dispositionOf(kind) == Disposition::Retry
           && job.retriesUsed < m_settings.retries && !job.resumeOff && m_settings.resumeMinBytes > 0
           && job.received >= m_settings.resumeMinBytes && job.length > 0 && job.received < job.length;
}

void Downloader::restartFromZero(Job &job, const QString &message)
{
    // Not a failure of the host (it served the start of this body), but the
    // body kept cannot be continued: it is dropped, and from now on this
    // request starts every attempt from its first byte. At most once per
    // request, so it adds at most one attempt.
    job.lastUrl = job.attempt ? job.attempt->url : QUrl();
    job.lastStatus = job.attempt ? job.attempt->httpStatus : 0;
    job.history.append(QStringLiteral("attempt %1: %2: %3; starting again from byte 0")
                           .arg(job.attempts)
                           .arg(job.lastUrl.toDisplayString(), message));
    job.resumeOff = true;
    discardAttempt(job);
    m_queue.push_front(job.id);
    schedulePump();
}

void Downloader::failAttempt(Job &job, NetError kind, const QString &message)
{
    const int mirror = job.attempt ? job.attempt->mirror : -1;
    const bool keep = worthResuming(job, kind);
    job.lastUrl = job.attempt ? job.attempt->url : QUrl();
    job.lastStatus = job.attempt ? job.attempt->httpStatus : 0;
    job.lastError = kind;
    job.lastMessage = job.lastUrl.isEmpty() ? message : job.lastUrl.toDisplayString() + QLatin1String(": ") + message;
    job.history.append(QStringLiteral("attempt %1: %2: %3%4")
                           .arg(job.attempts)
                           .arg(nameOf(kind), job.lastMessage,
                                keep ? QStringLiteral(" (%1 kept for the next attempt)").arg(bytes(job.received)) : QString()));
    discardAttempt(job, keep);
    job.resumeNext = keep;
    schedulePump();
    if (mirror >= 0 && demotesHost(kind))
        m_mirrors.demote(mirror);

    switch (dispositionOf(kind)) {
    case Disposition::Stop:
        break;
    case Disposition::NextHost:
        if (mirror >= 0)
            job.excluded.insert(mirror);
        if (m_mirrors.best(job.excluded) >= 0) {
            m_queue.push_front(job.id);
            return;
        }
        break;
    case Disposition::Retry: {
        if (job.retriesUsed >= m_settings.retries || m_mirrors.best(job.excluded) < 0)
            break;
        ++job.retriesUsed;
        const RequestId id = job.id;
        job.retryTimer.reset(new QTimer(this));
        job.retryTimer->setSingleShot(true);
        job.retryTimer->setTimerType(Qt::PreciseTimer);
        job.retryTimer->setInterval(retryPause(job.retriesUsed));
        connect(job.retryTimer.get(), &QTimer::timeout, this, [this, id] {
            Job *j = this->job(id);
            if (!j)
                return;
            j->retryTimer.reset();
            m_queue.push_front(id);
            schedulePump();
        });
        job.retryTimer->start();
        return;
    }
    }
    finishJob(job.id, failureOutcome(job));
}

std::chrono::milliseconds Downloader::retryPause(int retry) const
{
    const double base = double(m_settings.retryDelay.count()) * std::pow(2.0, double(std::min(retry, 40) - 1));
    double pause = std::min(base, double(m_settings.maxRetryDelay.count()));
    pause *= 1.0 - m_settings.retryJitter * QRandomGenerator::global()->generateDouble();
    return std::chrono::milliseconds(std::llround(std::max(pause, 0.0)));
}

Outcome Downloader::failureOutcome(const Job &job) const
{
    Outcome outcome;
    outcome.error = job.lastError == NetError::None ? NetError::InvalidRequest : job.lastError;
    outcome.message = job.lastMessage.isEmpty() ? QStringLiteral("no mirror left to try") : job.lastMessage;
    outcome.url = job.lastUrl;
    outcome.httpStatus = job.lastStatus;
    outcome.attempts = job.attempts;
    outcome.history = job.history;
    return outcome;
}

void Downloader::finishJob(RequestId id, Outcome outcome)
{
    const auto it = m_jobs.find(id);
    if (it == m_jobs.end())
        return;
    std::unique_ptr<Job> finished = std::move(it->second);
    m_jobs.erase(it);
    m_queue.erase(std::remove(m_queue.begin(), m_queue.end(), id), m_queue.end());
    discardAttempt(*finished);
    finished.reset();
    schedulePump();
    // Last: the slot may enqueue, cancel or start a nested loop.
    emit this->finished(id, outcome);
}

void Downloader::finishLater(RequestId id, Outcome outcome)
{
    // The request stops counting at once (its connection is aborted now);
    // only the signal waits for the event loop.
    const auto it = m_jobs.find(id);
    if (it == m_jobs.end())
        return;
    std::unique_ptr<Job> finished = std::move(it->second);
    m_jobs.erase(it);
    m_queue.erase(std::remove(m_queue.begin(), m_queue.end(), id), m_queue.end());
    discardAttempt(*finished);
    finished.reset();
    schedulePump();
    QMetaObject::invokeMethod(
        this, [this, id, outcome = std::move(outcome)] { emit this->finished(id, outcome); }, Qt::QueuedConnection);
}

} // namespace tavern::net
