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
#include <limits>

namespace tavern::net {

BodySink::~BodySink() = default;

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
    // The request's sink has begun this attempt and not ended it.
    bool sinkActive = false;
    QUrl url;
    QNetworkReply *reply = nullptr;
    TimerPtr connectTimer;
    TimerPtr stallTimer;
    std::unique_ptr<QSaveFile> file;
    QByteArray memory;
    QCryptographicHash md5{QCryptographicHash::Md5};
    qint64 received = 0;
    // The exact body length this attempt must deliver, or -1 if only the cap
    // bounds it (no range, no expected size, no Content-Length).
    qint64 expected = -1;
    bool headersChecked = false;
    int httpStatus = 0;
    QElapsedTimer sinceProgress;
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
    for (int i = 0; i < m_settings.parallel; ++i) {
        auto slot = std::make_unique<Slot>();
        slot->manager = new QNetworkAccessManager(this);
        m_slots.push_back(std::move(slot));
    }
}

Downloader::~Downloader()
{
    // Abort without signals: whoever deletes the Downloader is no longer
    // listening.
    for (auto &[id, job] : m_jobs)
        if (job->attempt)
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
    if (!job.request.destination.isEmpty()) {
        a.file = std::make_unique<QSaveFile>(job.request.destination);
        if (!a.file->open(QIODevice::WriteOnly)) {
            failAttempt(job, NetError::FileError, QStringLiteral("cannot open %1: %2").arg(job.request.destination, a.file->errorString()));
            return;
        }
    }
    if (job.request.sink) {
        QString message;
        const NetError begun = job.request.sink->begin(message);
        if (begun != NetError::None) {
            failAttempt(job, begun, message);
            return;
        }
        a.sinkActive = true;
    }

    QNetworkRequest request(a.url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(m_settings.maxRedirects);
    // Plain HTTP/1.1: the CDN speaks it (doc-2), and one connection per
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
    request.setRawHeader("User-Agent", "Tavern");
    if (job.request.range) {
        const ByteRange &range = *job.request.range;
        request.setRawHeader("Range", "bytes=" + QByteArray::number(range.offset) + '-'
                                          + QByteArray::number(range.offset + range.length - 1));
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
        if (Job *j = this->job(id); j && j->attempt)
            failAttempt(*j, NetError::Stalled,
                        QStringLiteral("no data for %1 after %2").arg(millis(m_settings.stallTimeout), bytes(j->attempt->received)));
    });

    a.reply = slot.manager->get(request);
    a.reply->setReadBufferSize(readBufferBytes);
    connect(a.reply, &QNetworkReply::requestSent, this, [this, id] {
        if (Job *j = this->job(id); j && j->attempt) {
            j->attempt->connectTimer->stop();
            j->attempt->stallTimer->start();
        }
    });
    // A redirect means a new connection, possibly to another host.
    connect(a.reply, &QNetworkReply::redirected, this, [this, id] {
        if (Job *j = this->job(id); j && j->attempt) {
            j->attempt->stallTimer->stop();
            j->attempt->connectTimer->start();
        }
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
    const bool ranged = job.request.range.has_value();
    const QString answered = QStringLiteral("answered %1").arg(status);

    if (status == 404 || status == 410)
        return failAttempt(job, NetError::NotFound, answered), false;
    if (status == 416)
        return failAttempt(job, NetError::RangeNotSatisfied, answered + QStringLiteral(" (range not satisfiable)")), false;
    if (status >= 500 || status == 408 || status == 429)
        return failAttempt(job, NetError::ServerError, answered), false;
    if (ranged && status == 200)
        // Reading on would mean receiving the whole archive (hundreds of MB)
        // to keep a few KB of it; give up at the headers instead and let
        // another mirror serve the range.
        return failAttempt(job, NetError::RangeNotSatisfied,
                           QStringLiteral("ignored the Range header and answered 200 with the whole object")),
               false;
    if (!ranged && status == 206)
        return failAttempt(job, NetError::BadResponse, QStringLiteral("answered 206 to a request without a range")), false;
    if (status != (ranged ? 206 : 200))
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

    if (ranged) {
        const ByteRange &want = *job.request.range;
        const qint64 wantLast = want.offset + want.length - 1;
        const QByteArray text = reply->rawHeader("Content-Range").trimmed();
        const auto got = parseContentRange(text);
        if (!got || got->first != want.offset || got->last != wantLast)
            return failAttempt(job, NetError::RangeNotSatisfied,
                               QStringLiteral("sent Content-Range '%1' for bytes %2-%3")
                                   .arg(QString::fromLatin1(text.left(80)))
                                   .arg(want.offset)
                                   .arg(wantLast)),
                   false;
        if (contentLength && *contentLength != want.length)
            return failAttempt(job, NetError::LengthMismatch,
                               QStringLiteral("announced %1 for a range of %2").arg(bytes(*contentLength), bytes(want.length))),
                   false;
        a.expected = want.length;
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
    }
    if (!a.file && !a.sinkActive && a.expected > 0)
        a.memory.reserve(qsizetype(a.expected));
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
        if (a.expected >= 0 && a.received + size > a.expected)
            return failAttempt(job, NetError::LengthMismatch,
                               QStringLiteral("sent more than the %1 expected").arg(bytes(a.expected))),
                   false;
        if (a.received + size > job.cap)
            return failAttempt(job, NetError::TooLarge,
                               QStringLiteral("sent more than the cap of %1").arg(bytes(job.cap))),
                   false;
        if (a.file) {
            if (a.file->write(chunk) != size)
                return failAttempt(job, NetError::FileError,
                                   QStringLiteral("cannot write %1: %2").arg(job.request.destination, a.file->errorString())),
                       false;
        } else if (a.sinkActive) {
            QString message;
            const NetError written = job.request.sink->write(chunk, message);
            if (written != NetError::None)
                return failAttempt(job, written, message), false;
        } else {
            a.memory.append(chunk);
        }
        if (job.request.expectedMd5)
            a.md5.addData(chunk);
        a.received += size;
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
    emit progress(job.id, a.received, a.expected);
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
        if (a.headersChecked && a.expected >= 0 && a.received < a.expected)
            return failAttempt(*j, NetError::LengthMismatch,
                               QStringLiteral("connection ended after %1 of %2 (%3)").arg(bytes(a.received), bytes(a.expected), qtSays));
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
    if (a.expected >= 0 && a.received != a.expected)
        return failAttempt(*j, NetError::LengthMismatch,
                           QStringLiteral("sent %1 of %2").arg(bytes(a.received), bytes(a.expected)));
    if (j->request.expectedMd5) {
        const QByteArray digest = a.md5.result();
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
    if (a.file && !a.file->commit())
        return failAttempt(job, NetError::FileError,
                           QStringLiteral("cannot finish %1: %2").arg(job.request.destination, a.file->errorString()));
    if (a.sinkActive) {
        QString message;
        const NetError ended = job.request.sink->end(message);
        if (ended != NetError::None)
            return failAttempt(job, ended, message);
        a.sinkActive = false;
    }
    Outcome outcome;
    outcome.url = a.url;
    outcome.httpStatus = a.httpStatus;
    outcome.size = a.received;
    outcome.attempts = job.attempts;
    outcome.history = job.history;
    if (!a.file)
        outcome.body = std::move(a.memory);
    const RequestId id = job.id;
    const qint64 received = a.received;
    // The final progress is sent once the request is no longer ours to
    // touch: finishJob() emits it first, so a listener sees 100% before the
    // result.
    emit progress(id, received, received);
    if (this->job(id))
        finishJob(id, std::move(outcome));
}

void Downloader::discardAttempt(Job &job)
{
    if (!job.attempt)
        return;
    Attempt &a = *job.attempt;
    if (a.reply) {
        // Disconnected first: abort() emits finished() synchronously, and
        // this attempt is already decided.
        QObject::disconnect(a.reply, nullptr, this, nullptr);
        a.reply->abort();
        a.reply->deleteLater();
        a.reply = nullptr;
    }
    if (a.file)
        a.file->cancelWriting();
    if (a.sinkActive) {
        a.sinkActive = false;
        job.request.sink->abort();
    }
    job.attempt.reset();
    if (job.slot) {
        job.slot->job = 0;
        job.slot = nullptr;
    }
}

void Downloader::failAttempt(Job &job, NetError kind, const QString &message)
{
    const int mirror = job.attempt ? job.attempt->mirror : -1;
    job.lastUrl = job.attempt ? job.attempt->url : QUrl();
    job.lastStatus = job.attempt ? job.attempt->httpStatus : 0;
    job.lastError = kind;
    job.lastMessage = job.lastUrl.isEmpty() ? message : job.lastUrl.toDisplayString() + QLatin1String(": ") + message;
    job.history.append(QStringLiteral("attempt %1: %2: %3").arg(job.attempts).arg(nameOf(kind), job.lastMessage));
    discardAttempt(job);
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
