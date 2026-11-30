// SPDX-License-Identifier: GPL-3.0-or-later
// The download layer against a scripted local server (testserver.h); nothing
// here touches the internet. Each test measures what the layer promises: how
// long a hung or cancelled request takes to end, how many times and with
// which pauses a request is retried, what a byte-range answer must look like,
// and that nothing a server sends can grow past the request's cap.
// Timeouts are a few hundred ms so the suite stays fast; the bounds checked
// leave room for a slow machine and for the sanitizer build.

#include <QtTest>

#include <QCryptographicHash>
#include <QDir>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <cmath>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "contentrange.h"
#include "downloader.h"
#include "fetch.h"
#include "testserver.h"

using namespace tavern::net;
using tavern::test::Hit;
using tavern::test::Script;
using tavern::test::TestServer;
using namespace std::chrono_literals;

namespace {

constexpr auto stall = 300ms;

// Short timers for the tests. The connect timeout is long except where a
// test is about it, so a slow sanitizer build cannot turn some other
// failure into a Timeout.
Settings quick()
{
    Settings settings;
    settings.parallel = 2;
    settings.connectTimeout = 3000ms;
    settings.stallTimeout = stall;
    settings.retries = 0;
    settings.retryDelay = 40ms;
    settings.maxRetryDelay = 5000ms;
    settings.retryJitter = 0;
    settings.progressInterval = 0ms;
    return settings;
}

QByteArray randomBytes(qsizetype size)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(22);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
}

tavern::Md5 md5Of(const QByteArray &data)
{
    const QByteArray digest = QCryptographicHash::hash(data, QCryptographicHash::Md5);
    tavern::Md5 key{};
    for (std::size_t i = 0; i < key.size(); ++i)
        key[i] = quint8(digest.at(qsizetype(i)));
    return key;
}

Request get(const char *path)
{
    Request request;
    request.path = QString::fromLatin1(path);
    return request;
}

Request ranged(const char *path, qint64 offset, qint64 length)
{
    Request request = get(path);
    request.range = ByteRange{offset, length};
    return request;
}

// Runs one request through the blocking helper and says how long it took.
Outcome timed(Downloader &downloader, Request request, qint64 &elapsedMs)
{
    QElapsedTimer clock;
    clock.start();
    Outcome outcome = fetch(downloader, std::move(request));
    elapsedMs = clock.elapsed();
    return outcome;
}

QString explain(const Outcome &outcome)
{
    return nameOf(outcome.error) + QLatin1String(": ") + outcome.message + QLatin1String(" | ")
           + outcome.history.join(QLatin1String(" | "));
}

// Binds the outcome once: QVERIFY2 evaluates its message even on success,
// so passing fetch(...) straight in would run the request twice.
#define EXPECT_ERROR(expression, kind)                                                                  \
    do {                                                                                                \
        const Outcome expectErrorOutcome = (expression);                                                \
        QVERIFY2(expectErrorOutcome.error == (kind), qPrintable(explain(expectErrorOutcome)));          \
    } while (false)

// A listening socket whose accept queue is already full (backlog 0 with one
// connection waiting that nobody accepts): the kernel then drops further
// SYNs, so a connect to it hangs the way it does to a dead host, without
// leaving the machine.
class HangingPort {
public:
    HangingPort()
    {
        m_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof address;
        if (m_fd < 0 || ::bind(m_fd, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0
            || ::listen(m_fd, 0) != 0 || ::getsockname(m_fd, reinterpret_cast<sockaddr *>(&address), &length) != 0)
            return;
        m_port = ntohs(address.sin_port);
        m_filler.connectToHost(QHostAddress::LocalHost, m_port);
        if (!m_filler.waitForConnected(2000))
            m_port = 0;
    }
    ~HangingPort()
    {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    // Whether a second connection really hangs here.
    bool hangs()
    {
        if (m_port == 0)
            return false;
        QTcpSocket probe;
        probe.connectToHost(QHostAddress::LocalHost, m_port);
        return !probe.waitForConnected(300);
    }
    QUrl base() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_port)); }

private:
    int m_fd = -1;
    quint16 m_port = 0;
    QTcpSocket m_filler;
};

} // namespace

class TestNet : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();

    // Header parsers.
    void contentLengthParser();
    void contentRangeParser_data();
    void contentRangeParser();

    // Plain requests.
    void wholeBodyToMemory();
    void expectedMd5();
    void expectedSize();
    void compressedBodyRefused();

    // #1 connect and no-data timeouts.
    void connectTimeout();
    void stallBeforeHeaders();
    void stallMidBody();
    void slowTrickleIsNotAStall();

    // #2 bounded retries with growing pauses, only when worth it.
    void retriesWithGrowingPauses();
    void retryRecoversFromDroppedBody();
    void notFoundIsNotRetried();
    void forbiddenIsNotRetried();
    void retryPauseIsCapped();
    void jitterKeepsPausesGrowing();

    // #3 byte ranges, checked.
    void rangeExact();
    void rangeIgnoredByServer();
    void rangeWrongContentRange();
    void rangeNotSatisfiable();
    void rangeBodyShort();
    void rangeBodyLong();
    void rangeContentLengthLie();
    void rangeFollowsRedirect();

    // Caps.
    void tooLargeByHeader();
    void tooLargeEndlessBodyInMemory();
    void tooLargeEndlessBodyToFile();
    void memoryCapRefusesLargeRequests();

    // Files and progress.
    void streamToFileWithProgress();
    void failedFileDownloadLeavesNothing();

    // #4 cancellation within a second.
    void cancelInFlight();
    void cancelDuringRetryPause();
    void cancelQueued();
    void cancelAllUnblocksFetchAll();
    void cancelFromProgressHandler();
    void deleteWhileRunning();
    void deleteWhileFetchAllWaits();

    // Mirrors.
    void failingMirrorIsDemoted();
    void notFoundTriesNextMirrorWithoutDemotion();
    void allMirrorsNotFound();

    // Concurrency is a parameter.
    void parallelLimit();
    void parallelBeyondQtPerHostLimit();
    void fetchAllKeepsOrder();

    // Unusable requests are refused before anything is sent.
    void invalidRequests();

    // The speed floor.
    void dribbleIsCutByTheSpeedFloor();
    void dribblingMirrorGivesWayToTheNext();
    void slowSteadyLineIsNotCut();
    void shortBodyBelowTheFloorIsNotCut();

    // A broken body goes on from its last byte.
    void validatorParsers();
    void resumeWholeObject_data();
    void resumeWholeObject();
    void resumeRangeOfAnArchive_data();
    void resumeRangeOfAnArchive();
    void resumeAcrossMirrorsByLastModified();
    void resumeWithoutValidatorOnlyWhenProven();
    void ignoredRangeStartsTheObjectAgain();
    void ignoredRangeOfARangeStartsAgain();
    void wrongContentRangeStartsAgain();
    void unsatisfiableRestStartsAgain();
    void changedObjectIsNeverGlued();
    void changedObjectBehindAnIgnoredIfRange();
    void changedObjectWithoutValidatorFailsItsMd5();
    void smallBodyStartsAgain();

private:
    std::unique_ptr<TestServer> m_server;
    std::unique_ptr<TestServer> m_second;
};

void TestNet::initTestCase()
{
    qRegisterMetaType<tavern::net::Outcome>();
    qRegisterMetaType<tavern::net::RequestId>("tavern::net::RequestId");
}

void TestNet::init()
{
    m_server = std::make_unique<TestServer>();
    m_second = std::make_unique<TestServer>();
    QVERIFY(m_server->listen());
    QVERIFY(m_second->listen());
}

void TestNet::cleanup()
{
    m_server.reset();
    m_second.reset();
}

void TestNet::contentLengthParser()
{
    QCOMPARE(parseContentLength("0"), std::optional<qint64>(0));
    QCOMPARE(parseContentLength("28868"), std::optional<qint64>(28868));
    QCOMPARE(parseContentLength("9223372036854775807"), std::optional<qint64>(Q_INT64_C(9223372036854775807)));
    for (const char *bad : {"", "-1", "+1", " 1", "1 ", "1,1", "0x10", "9223372036854775808", "99999999999999999999"})
        QVERIFY2(!parseContentLength(bad), bad);
}

void TestNet::contentRangeParser_data()
{
    QTest::addColumn<QByteArray>("text");
    QTest::addColumn<bool>("valid");
    QTest::addColumn<qint64>("first");
    QTest::addColumn<qint64>("last");
    QTest::addColumn<qint64>("complete");
    QTest::newRow("known total") << QByteArray("bytes 100-149/1000") << true << qint64(100) << qint64(149) << qint64(1000);
    QTest::newRow("unknown total") << QByteArray("bytes 0-0/*") << true << qint64(0) << qint64(0) << qint64(-1);
    QTest::newRow("unit case") << QByteArray("Bytes 5-9/10") << true << qint64(5) << qint64(9) << qint64(10);
    QTest::newRow("last beyond total") << QByteArray("bytes 5-10/10") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("reversed") << QByteArray("bytes 9-5/10") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("unsatisfied form") << QByteArray("bytes */1000") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("no unit") << QByteArray("100-149/1000") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("other unit") << QByteArray("items 1-2/3") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("space inside") << QByteArray("bytes 100 -149/1000") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("trailing junk") << QByteArray("bytes 1-2/3x") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("negative") << QByteArray("bytes -1-2/3") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("overflow") << QByteArray("bytes 1-99999999999999999999/*") << false << qint64(0) << qint64(0) << qint64(0);
    QTest::newRow("empty") << QByteArray() << false << qint64(0) << qint64(0) << qint64(0);
}

void TestNet::contentRangeParser()
{
    QFETCH(QByteArray, text);
    QFETCH(bool, valid);
    const auto range = parseContentRange(text);
    QCOMPARE(range.has_value(), valid);
    if (valid) {
        QFETCH(qint64, first);
        QFETCH(qint64, last);
        QFETCH(qint64, complete);
        QCOMPARE(range->first, first);
        QCOMPARE(range->last, last);
        QCOMPARE(range->complete, complete);
    }
}

void TestNet::wholeBodyToMemory()
{
    const QByteArray body = randomBytes(5000);
    m_server->route("/tpr/hs/config/ab/cd/abcd", Script{.body = body});
    Downloader downloader({m_server->base()}, quick());
    const Outcome outcome = fetch(downloader, get("tpr/hs/config/ab/cd/abcd"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.size, body.size());
    QCOMPARE(outcome.httpStatus, 200);
    QCOMPARE(outcome.attempts, 1);
    QCOMPARE(outcome.url.path(), QStringLiteral("/tpr/hs/config/ab/cd/abcd"));
}

void TestNet::expectedMd5()
{
    const QByteArray body = randomBytes(836);
    m_server->route("/config", Script{.body = body});
    Settings settings = quick();
    settings.retries = 2;
    Downloader downloader({m_server->base()}, settings);

    Request right = get("config");
    right.expectedMd5 = md5Of(body);
    const Outcome good = fetch(downloader, right);
    QVERIFY2(good.ok(), qPrintable(explain(good)));

    // A wrong MD5 is worth retrying (corruption on the way), so it is tried
    // 1 + retries times and then reported as a Mismatch.
    Request wrong = get("config");
    wrong.expectedMd5 = md5Of("something else");
    const Outcome bad = fetch(downloader, wrong);
    EXPECT_ERROR(bad, NetError::Mismatch);
    QVERIFY(bad.body.isEmpty());
    QCOMPARE(bad.attempts, 3);
    QCOMPARE(m_server->hitCount("/config"), 1 + 3);
}

void TestNet::expectedSize()
{
    m_server->route("/object", Script{.body = randomBytes(1000)});
    Downloader downloader({m_server->base()}, quick());
    Request exact = get("object");
    exact.expectedSize = 1000;
    QVERIFY(fetch(downloader, exact).ok());
    Request other = get("object");
    other.expectedSize = 999;
    EXPECT_ERROR(fetch(downloader, other), NetError::LengthMismatch);
}

void TestNet::compressedBodyRefused()
{
    m_server->route("/gz", Script{.body = "not really gzip", .headers = {{"Content-Encoding", "gzip"}}});
    Downloader downloader({m_server->base()}, quick());
    EXPECT_ERROR(fetch(downloader, get("gz")), NetError::BadResponse);
}

void TestNet::connectTimeout()
{
    HangingPort port;
    if (!port.hangs())
        QSKIP("this kernel completes connections beyond a full accept queue; cannot make a hanging connect locally");
    Settings settings = quick();
    settings.connectTimeout = 300ms;
    settings.stallTimeout = 5000ms;
    Downloader downloader({port.base()}, settings);
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("anything"), elapsed);
    EXPECT_ERROR(outcome, NetError::Timeout);
    qInfo("connect timeout 300 ms: ended after %lld ms", elapsed);
    QVERIFY2(elapsed >= 290 && elapsed < 1500, qPrintable(QString::number(elapsed)));
}

void TestNet::stallBeforeHeaders()
{
    // Connected, request sent, then silence. The connect timer (3 s) must
    // have handed over to the stall timer (300 ms) once the request was
    // sent, so this ends as Stalled after 300 ms, not as Timeout after 3 s.
    m_server->route("/silent", Script{.body = "late", .headerDelayMs = 10'000});
    Downloader downloader({m_server->base()}, quick());
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("silent"), elapsed);
    EXPECT_ERROR(outcome, NetError::Stalled);
    qInfo("silent server, stall timeout 300 ms: ended after %lld ms", elapsed);
    QVERIFY2(elapsed >= 290 && elapsed < 1500, qPrintable(QString::number(elapsed)));
}

void TestNet::stallMidBody()
{
    m_server->route("/half", Script{.body = randomBytes(100'000), .sendBytes = 40'000, .then = Script::Then::Stall});
    Downloader downloader({m_server->base()}, quick());
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("half"), elapsed);
    EXPECT_ERROR(outcome, NetError::Stalled);
    QVERIFY2(outcome.message.contains(QLatin1String("40000 bytes")), qPrintable(outcome.message));
    QVERIFY(outcome.body.isEmpty());
    qInfo("body stops after 40000 of 100000 bytes, stall timeout 300 ms: ended after %lld ms", elapsed);
    QVERIFY2(elapsed >= 290 && elapsed < 1500, qPrintable(QString::number(elapsed)));
}

void TestNet::slowTrickleIsNotAStall()
{
    // 12 bytes, one every 100 ms: 1.2 s in all, four times the stall timeout,
    // but never 300 ms without data. The stall timer measures silence, not
    // the length of the transfer.
    m_server->route("/trickle", Script{.body = "abcdefghijkl", .trickleIntervalMs = 100, .trickleBytes = 1});
    Downloader downloader({m_server->base()}, quick());
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("trickle"), elapsed);
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, QByteArray("abcdefghijkl"));
    qInfo("12 bytes trickled over %lld ms with a 300 ms stall timeout: succeeded", elapsed);
    QVERIFY(elapsed > 1000);
}

void TestNet::retriesWithGrowingPauses()
{
    m_server->route("/busy", Script{.status = 503, .body = "busy"});
    Settings settings = quick();
    settings.retries = 3;
    Downloader downloader({m_server->base()}, settings);
    const Outcome outcome = fetch(downloader, get("busy"));
    EXPECT_ERROR(outcome, NetError::ServerError);
    QCOMPARE(outcome.httpStatus, 503);
    QCOMPARE(outcome.attempts, 4);
    QCOMPARE(outcome.history.size(), 4);

    const QList<Hit> hits = m_server->hits("/busy");
    QCOMPARE(hits.size(), 4);
    QList<qint64> gaps;
    for (qsizetype i = 1; i < hits.size(); ++i)
        gaps.append(hits[i].atMs - hits[i - 1].atMs);
    qInfo("3 retries, base pause 40 ms: gaps between requests %lld, %lld, %lld ms", gaps[0], gaps[1], gaps[2]);
    // 40, 80, 160 ms planned; each gap is at least its pause and each is
    // longer than the one before.
    QVERIFY2(gaps[0] >= 40 && gaps[1] >= 80 && gaps[2] >= 160, "a pause was shorter than planned");
    QVERIFY2(gaps[0] < gaps[1] && gaps[1] < gaps[2], "pauses did not grow");
}

void TestNet::retryRecoversFromDroppedBody()
{
    const QByteArray body = randomBytes(50'000);
    m_server->route("/flaky", QList<Script>{Script{.body = body, .sendBytes = 20'000}, Script{.body = body}});
    Settings settings = quick();
    settings.retries = 2;
    Downloader downloader({m_server->base()}, settings);
    const Outcome outcome = fetch(downloader, get("flaky"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.attempts, 2);
    QCOMPARE(outcome.history.size(), 1);
    QVERIFY2(outcome.history.first().contains(QLatin1String("length-mismatch")), qPrintable(outcome.history.first()));
}

void TestNet::notFoundIsNotRetried()
{
    m_server->route("/gone", Script{.status = 404, .body = "no"});
    Settings settings = quick();
    settings.retries = 5;
    settings.retryDelay = 2000ms;
    Downloader downloader({m_server->base()}, settings);
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("gone"), elapsed);
    EXPECT_ERROR(outcome, NetError::NotFound);
    QCOMPARE(outcome.attempts, 1);
    QCOMPARE(m_server->hitCount("/gone"), 1);
    QVERIFY2(elapsed < 1000, "a 404 waited for a retry pause");
}

void TestNet::forbiddenIsNotRetried()
{
    m_server->route("/no", Script{.status = 403});
    Settings settings = quick();
    settings.retries = 5;
    Downloader downloader({m_server->base()}, settings);
    EXPECT_ERROR(fetch(downloader, get("no")), NetError::HttpError);
    QCOMPARE(m_server->hitCount("/no"), 1);
}

void TestNet::retryPauseIsCapped()
{
    m_server->route("/err", Script{.status = 500});
    Settings settings = quick();
    settings.retries = 4;
    settings.retryDelay = 100ms;
    settings.maxRetryDelay = 150ms;
    Downloader downloader({m_server->base()}, settings);
    EXPECT_ERROR(fetch(downloader, get("err")), NetError::ServerError);
    const QList<Hit> hits = m_server->hits("/err");
    QCOMPARE(hits.size(), 5);
    // Planned 100, 150, 150, 150 (200, 400, 800 capped).
    for (qsizetype i = 2; i < hits.size(); ++i) {
        const qint64 gap = hits[i].atMs - hits[i - 1].atMs;
        QVERIFY2(gap >= 150 && gap < 400, qPrintable(QString::number(gap)));
    }
}

void TestNet::jitterKeepsPausesGrowing()
{
    // With jitter each pause is shortened at random by up to 40 %; planned
    // 60, 120, 240 ms, so each pause is at least 36, 72, 144 ms and, because
    // the jitter is below one half, still longer than the whole planned
    // pause before it.
    //
    // What the server sees between two requests is the pause plus the time
    // the answer and the next request take on their way, which a loaded
    // machine stretches by any amount. So the gaps are held only to the
    // pauses' lower bounds (the retry timer is a precise one, which never
    // fires early, and the way only adds); that each pause is longer than
    // the one before follows from those bounds and is checked on the
    // planned numbers, not on the clock.
    Settings settings = quick();
    settings.retries = 3;
    settings.retryDelay = 60ms;
    settings.retryJitter = 0.4;
    const QList<qint64> planned{60, 120, 240};
    QList<qint64> shortest;
    for (const qint64 pause : planned)
        shortest.append(qint64(std::ceil(double(pause) * (1.0 - settings.retryJitter))));
    QCOMPARE(shortest, (QList<qint64>{36, 72, 144}));
    for (qsizetype n = 1; n < planned.size(); ++n)
        QVERIFY2(shortest[n] > planned[n - 1], qPrintable(QStringLiteral("pause %1 may be shorter than pause %2").arg(n + 1).arg(n)));
    for (int round = 0; round < 3; ++round) {
        TestServer server;
        QVERIFY(server.listen());
        server.route("/busy", Script{.status = 503});
        Downloader downloader({server.base()}, settings);
        EXPECT_ERROR(fetch(downloader, get("busy")), NetError::ServerError);
        const QList<Hit> hits = server.hits("/busy");
        QCOMPARE(hits.size(), 4);
        for (qsizetype n = 1; n < hits.size(); ++n) {
            const qint64 gap = hits[n].atMs - hits[n - 1].atMs;
            QVERIFY2(gap >= shortest[n - 1], qPrintable(QStringLiteral("gap %1 is %2 ms, the pause alone is at least %3 ms")
                                                            .arg(n).arg(gap).arg(shortest[n - 1])));
        }
        qInfo("jitter 0.4, planned 60/120/240 ms: gaps %lld, %lld, %lld ms (pause and way)", hits[1].atMs - hits[0].atMs,
              hits[2].atMs - hits[1].atMs, hits[3].atMs - hits[2].atMs);
    }
}

void TestNet::rangeExact()
{
    const QByteArray archive = randomBytes(200'000);
    m_server->route("/tpr/hs/data/01/a1/01a1", Script{.body = archive});
    Downloader downloader({m_server->base()}, quick());
    const Outcome outcome = fetch(downloader, ranged("tpr/hs/data/01/a1/01a1", 123'456, 28'868));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.httpStatus, 206);
    QCOMPARE(outcome.body, archive.mid(123'456, 28'868));
    QCOMPARE(m_server->hits("/tpr/hs/data/01/a1/01a1").first().range, QByteArray("bytes=123456-152323"));
}

void TestNet::rangeIgnoredByServer()
{
    // A server that answers 200 with the whole object (here 30 MB, an
    // archive in real life) is given up on at the headers: nothing of the
    // body is kept and the request ends at once instead of downloading it.
    m_server->route("/archive", Script{.body = QByteArray(30 * 1024 * 1024, 'a'), .honourRange = false});
    Settings settings = quick();
    settings.retries = 3;
    Downloader downloader({m_server->base()}, settings);
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, ranged("archive", 10, 20), elapsed);
    EXPECT_ERROR(outcome, NetError::RangeNotSatisfied);
    QCOMPARE(outcome.httpStatus, 200);
    QVERIFY(outcome.body.isEmpty());
    // Not retried on the same host: it would ignore the range again.
    QCOMPARE(m_server->hitCount("/archive"), 1);
    qInfo("range ignored by a server sending 30 MB: ended after %lld ms", elapsed);
    QVERIFY(elapsed < 1000);
}

void TestNet::rangeWrongContentRange()
{
    m_server->route("/archive", Script{.body = randomBytes(20), .contentRange = QByteArray("bytes 0-19/1000")});
    Downloader downloader({m_server->base()}, quick());
    const Outcome outcome = fetch(downloader, ranged("archive", 10, 20));
    EXPECT_ERROR(outcome, NetError::RangeNotSatisfied);
    QVERIFY(outcome.message.contains(QLatin1String("bytes 0-19/1000")));
}

void TestNet::rangeNotSatisfiable()
{
    m_server->route("/archive", Script{.status = 416, .headers = {{"Content-Range", "bytes */100"}}});
    Downloader downloader({m_server->base()}, quick());
    EXPECT_ERROR(fetch(downloader, ranged("archive", 1000, 10)), NetError::RangeNotSatisfied);
}

void TestNet::rangeBodyShort()
{
    // Right status, right Content-Range and Content-Length, then the
    // connection closes 20 bytes early.
    m_server->route("/archive", Script{.body = randomBytes(1000), .sendBytes = 30});
    Downloader downloader({m_server->base()}, quick());
    const Outcome outcome = fetch(downloader, ranged("archive", 100, 50));
    EXPECT_ERROR(outcome, NetError::LengthMismatch);
    QVERIFY(outcome.body.isEmpty());
}

void TestNet::rangeBodyLong()
{
    // Right Content-Range, no Content-Length, and 80 bytes for a range of 50
    // before the server closes: cut off at the 51st byte.
    m_server->route("/archive", Script{.body = randomBytes(80), .contentRange = QByteArray("bytes 100-149/1000"),
                                       .contentLength = -2});
    Downloader downloader({m_server->base()}, quick());
    const Outcome outcome = fetch(downloader, ranged("archive", 100, 50));
    EXPECT_ERROR(outcome, NetError::LengthMismatch);
    QVERIFY2(outcome.message.contains(QLatin1String("more than")), qPrintable(outcome.message));
}

void TestNet::rangeContentLengthLie()
{
    m_server->route("/archive", Script{.body = randomBytes(60), .contentRange = QByteArray("bytes 100-149/1000"),
                                       .contentLength = 60});
    Downloader downloader({m_server->base()}, quick());
    EXPECT_ERROR(fetch(downloader, ranged("archive", 100, 50)), NetError::LengthMismatch);
}

void TestNet::rangeFollowsRedirect()
{
    const QByteArray archive = randomBytes(5000);
    m_server->route("/old", Script{.status = 302, .headers = {{"Location", "/new"}}});
    m_server->route("/new", Script{.body = archive});
    Downloader downloader({m_server->base()}, quick());
    const Outcome outcome = fetch(downloader, ranged("old", 1000, 100));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, archive.mid(1000, 100));
    QCOMPARE(m_server->hits("/new").first().range, QByteArray("bytes=1000-1099"));
}

void TestNet::tooLargeByHeader()
{
    m_server->route("/huge", Script{.body = "x", .contentLength = Q_INT64_C(1'000'000'000'000), .then = Script::Then::Stall});
    Downloader downloader({m_server->base()}, quick());
    Request request = get("huge");
    request.maxBytes = 1024 * 1024;
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, request, elapsed);
    EXPECT_ERROR(outcome, NetError::TooLarge);
    QVERIFY(outcome.body.isEmpty());
    QVERIFY2(elapsed < 1000, "waited for a body announced as too large");
}

void TestNet::tooLargeEndlessBodyInMemory()
{
    // No Content-Length and a body that never ends: the request stops at its
    // cap, having stored at most the cap, and the server stops sending.
    m_server->route("/endless", Script{.contentLength = -2, .endless = true});
    Downloader downloader({m_server->base()}, quick());
    Request request = get("endless");
    request.maxBytes = 2 * 1024 * 1024;
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, request, elapsed);
    EXPECT_ERROR(outcome, NetError::TooLarge);
    QVERIFY(outcome.body.isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(m_server->openConnections(), 0, 2000);
    const qint64 sent = m_server->bodyBytesWritten();
    qInfo("endless body, cap 2 MiB: stopped after %lld ms, server wrote %lld bytes before the client hung up", elapsed, sent);
    QVERIFY(sent < 64 * 1024 * 1024);
}

void TestNet::tooLargeEndlessBodyToFile()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    m_server->route("/endless", Script{.contentLength = -2, .endless = true});
    Downloader downloader({m_server->base()}, quick());
    Request request = get("endless");
    request.destination = directory.filePath(QStringLiteral("archive"));
    request.maxBytes = 3 * 1024 * 1024;
    const Outcome outcome = fetch(downloader, request);
    EXPECT_ERROR(outcome, NetError::TooLarge);
    // Neither the file nor QSaveFile's temporary is left behind.
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot), QStringList());
}

void TestNet::memoryCapRefusesLargeRequests()
{
    m_server->route("/big", Script{.body = "x"});
    Settings settings = quick();
    settings.maxMemoryBytes = 1000;
    Downloader downloader({m_server->base()}, settings);
    Request sized = get("big");
    sized.expectedSize = 1001;
    EXPECT_ERROR(fetch(downloader, sized), NetError::InvalidRequest);
    EXPECT_ERROR(fetch(downloader, ranged("big", 0, 1001)), NetError::InvalidRequest);
    QCOMPARE(m_server->hitCount("/big"), 0);
}

void TestNet::streamToFileWithProgress()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QByteArray body = randomBytes(8 * 1024 * 1024);
    m_server->route("/install", Script{.body = body});
    Downloader downloader({m_server->base()}, quick());
    QList<QPair<qint64, qint64>> reports;
    connect(&downloader, &Downloader::progress, this,
            [&](RequestId, qint64 received, qint64 total) { reports.append(qMakePair(received, total)); });
    Request request = get("install");
    request.destination = directory.filePath(QStringLiteral("install.bin"));
    request.expectedSize = body.size();
    request.expectedMd5 = md5Of(body);
    const Outcome outcome = fetch(downloader, request);
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QVERIFY(outcome.body.isEmpty());
    QCOMPARE(outcome.size, body.size());
    QFile file(request.destination);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.readAll() == body);

    QVERIFY(reports.size() >= 2);
    for (qsizetype i = 1; i < reports.size(); ++i)
        QVERIFY(reports[i].first >= reports[i - 1].first);
    QCOMPARE(reports.last().first, body.size());
    QCOMPARE(reports.last().second, body.size());
    QCOMPARE(reports.first().second, body.size());
    qInfo("8 MiB to a file: %lld progress reports, last %lld of %lld bytes", qint64(reports.size()),
          reports.last().first, reports.last().second);
}

void TestNet::failedFileDownloadLeavesNothing()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    m_server->route("/install", Script{.body = randomBytes(500'000), .sendBytes = 200'000});
    Downloader downloader({m_server->base()}, quick());
    Request request = get("install");
    request.destination = directory.filePath(QStringLiteral("install.bin"));
    EXPECT_ERROR(fetch(downloader, request), NetError::LengthMismatch);
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot), QStringList());

    // A directory that does not exist is a FileError and stops at once.
    request.destination = directory.filePath(QStringLiteral("missing/install.bin"));
    EXPECT_ERROR(fetch(downloader, request), NetError::FileError);
}

void TestNet::cancelInFlight()
{
    m_server->route("/hang", Script{.body = randomBytes(100'000), .sendBytes = 10'000, .then = Script::Then::Stall});
    Settings settings = quick();
    settings.stallTimeout = 60'000ms;
    Downloader downloader({m_server->base()}, settings);
    QSignalSpy finished(&downloader, &Downloader::finished);
    const RequestId id = downloader.enqueue(get("hang"));
    QTRY_COMPARE_WITH_TIMEOUT(m_server->hitCount("/hang"), 1, 3000);
    QTest::qWait(200);
    QCOMPARE(finished.count(), 0);

    QElapsedTimer clock;
    clock.start();
    QVERIFY(downloader.cancel(id));
    QVERIFY(finished.wait(1000) || finished.count() == 1);
    const qint64 elapsed = clock.elapsed();
    QCOMPARE(finished.count(), 1);
    const Outcome outcome = finished.first().at(1).value<Outcome>();
    EXPECT_ERROR(outcome, NetError::Cancelled);
    qInfo("cancel of a transfer hung mid-body: finished() after %lld ms", elapsed);
    QVERIFY(elapsed < 1000);
    QCOMPARE(downloader.unfinished(), 0);
    // The connection is really closed, not left hanging in the background.
    QTRY_COMPARE_WITH_TIMEOUT(m_server->openConnections(), 0, 1000);
    QVERIFY(!downloader.cancel(id));
}

void TestNet::cancelDuringRetryPause()
{
    m_server->route("/busy", Script{.status = 503});
    Settings settings = quick();
    settings.retries = 3;
    settings.retryDelay = 10'000ms;
    settings.maxRetryDelay = 10'000ms;
    Downloader downloader({m_server->base()}, settings);
    QSignalSpy finished(&downloader, &Downloader::finished);
    const RequestId id = downloader.enqueue(get("busy"));
    QTRY_COMPARE_WITH_TIMEOUT(m_server->hitCount("/busy"), 1, 3000);
    QTest::qWait(100);
    QElapsedTimer clock;
    clock.start();
    QVERIFY(downloader.cancel(id));
    QVERIFY(finished.wait(1000) || finished.count() == 1);
    qInfo("cancel during a 10 s retry pause: finished() after %lld ms", clock.elapsed());
    QVERIFY(clock.elapsed() < 1000);
    const Outcome outcome = finished.first().at(1).value<Outcome>();
    EXPECT_ERROR(outcome, NetError::Cancelled);
    QCOMPARE(outcome.attempts, 1);
    QCOMPARE(outcome.history.size(), 1);
}

void TestNet::cancelQueued()
{
    m_server->route("/hang", Script{.body = "x", .headerDelayMs = 10'000});
    m_server->route("/later", Script{.body = "y"});
    Settings settings = quick();
    settings.parallel = 1;
    settings.stallTimeout = 60'000ms;
    Downloader downloader({m_server->base()}, settings);
    QSignalSpy finished(&downloader, &Downloader::finished);
    const RequestId first = downloader.enqueue(get("hang"));
    const RequestId second = downloader.enqueue(get("later"));
    QTRY_COMPARE_WITH_TIMEOUT(m_server->hitCount("/hang"), 1, 3000);
    QVERIFY(downloader.cancel(second));
    QVERIFY(finished.wait(1000));
    QCOMPARE(finished.first().at(0).value<RequestId>(), second);
    const Outcome outcome = finished.first().at(1).value<Outcome>();
    EXPECT_ERROR(outcome, NetError::Cancelled);
    QCOMPARE(outcome.attempts, 0);
    QCOMPARE(m_server->hitCount("/later"), 0);
    QVERIFY(downloader.cancel(first));
}

void TestNet::cancelAllUnblocksFetchAll()
{
    // The command line's case: blocked in fetchAll(), and something on the
    // event loop (a SIGINT notifier in real life, a timer here) cancels.
    m_server->route("/hang", Script{.body = "x", .sendBytes = 0, .then = Script::Then::Stall});
    Settings settings = quick();
    settings.stallTimeout = 60'000ms;
    settings.parallel = 2;
    Downloader downloader({m_server->base()}, settings);
    QTimer::singleShot(300, &downloader, [&downloader] { downloader.cancelAll(); });
    QElapsedTimer clock;
    clock.start();
    const std::vector<Outcome> outcomes = fetchAll(downloader, {get("hang"), get("hang"), get("hang")});
    const qint64 elapsed = clock.elapsed();
    QCOMPARE(outcomes.size(), std::size_t(3));
    for (const Outcome &outcome : outcomes)
        EXPECT_ERROR(outcome, NetError::Cancelled);
    qInfo("fetchAll of 3 hung requests, cancelAll at 300 ms: returned after %lld ms", elapsed);
    QVERIFY(elapsed < 300 + 1000);
}

void TestNet::cancelFromProgressHandler()
{
    // A listener may cancel from inside progress(); the Downloader must not
    // touch the request afterwards (the sanitizer build checks this).
    m_server->route("/big", Script{.body = randomBytes(4 * 1024 * 1024), .trickleIntervalMs = 5, .trickleBytes = 64 * 1024});
    Settings settings = quick();
    settings.stallTimeout = 5000ms;
    Downloader downloader({m_server->base()}, settings);
    connect(&downloader, &Downloader::progress, this, [&downloader](RequestId id, qint64 received, qint64) {
        if (received > 0)
            downloader.cancel(id);
    });
    const Outcome outcome = fetch(downloader, get("big"));
    EXPECT_ERROR(outcome, NetError::Cancelled);
    QCOMPARE(downloader.unfinished(), 0);
}

void TestNet::deleteWhileRunning()
{
    // One request in flight, one waiting for a retry, one queued: deleting
    // the Downloader aborts all three without a signal, a crash or a leak.
    m_server->route("/hang", Script{.body = "x", .sendBytes = 0, .then = Script::Then::Stall});
    m_server->route("/busy", Script{.status = 503});
    Settings settings = quick();
    settings.parallel = 2;
    settings.retries = 3;
    settings.retryDelay = 10'000ms;
    settings.stallTimeout = 60'000ms;
    auto downloader = std::make_unique<Downloader>(QList<QUrl>{m_server->base()}, settings);
    QSignalSpy finished(downloader.get(), &Downloader::finished);
    downloader->enqueue(get("hang"));
    downloader->enqueue(get("busy"));
    downloader->enqueue(get("hang"));
    QTRY_COMPARE_WITH_TIMEOUT(m_server->hitCount("/busy"), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(m_server->hitCount("/hang"), 2, 3000);
    QCOMPARE(downloader->unfinished(), 3);
    downloader.reset();
    QTest::qWait(100);
    QCOMPARE(finished.count(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(m_server->openConnections(), 0, 1000);
}

void TestNet::deleteWhileFetchAllWaits()
{
    m_server->route("/hang", Script{.body = "x", .sendBytes = 0, .then = Script::Then::Stall});
    Settings settings = quick();
    settings.stallTimeout = 60'000ms;
    auto *downloader = new Downloader({m_server->base()}, settings);
    QTimer::singleShot(200, this, [downloader] { delete downloader; });
    QElapsedTimer clock;
    clock.start();
    const std::vector<Outcome> outcomes = fetchAll(*downloader, {get("hang"), get("hang")});
    QVERIFY(clock.elapsed() < 1200);
    QCOMPARE(outcomes.size(), std::size_t(2));
    for (const Outcome &outcome : outcomes)
        EXPECT_ERROR(outcome, NetError::Cancelled);
}

void TestNet::failingMirrorIsDemoted()
{
    const QByteArray body = randomBytes(3000);
    m_server->route("/object", Script{.status = 503});
    m_second->route("/object", Script{.body = body});
    Settings settings = quick();
    settings.retries = 3;
    Downloader downloader({m_server->base(), m_second->base()}, settings);
    const Outcome first = fetch(downloader, get("object"));
    QVERIFY2(first.ok(), qPrintable(explain(first)));
    QCOMPARE(first.body, body);
    QCOMPARE(first.attempts, 2);
    QCOMPARE(first.url.port(), m_second->base().port());
    QCOMPARE(downloader.mirrorOrder(), (QList<QUrl>{m_second->base(), m_server->base()}));

    // The next request goes to the good mirror first and never pays for the
    // bad one again.
    const Outcome second = fetch(downloader, get("object"));
    QVERIFY(second.ok());
    QCOMPARE(second.attempts, 1);
    QCOMPARE(m_server->hitCount("/object"), 1);
    QCOMPARE(m_second->hitCount("/object"), 2);
}

void TestNet::notFoundTriesNextMirrorWithoutDemotion()
{
    m_server->route("/object", Script{.status = 404});
    m_second->route("/object", Script{.body = "here"});
    m_server->route("/other", Script{.body = "first has this one"});
    Settings settings = quick();
    settings.retries = 3;
    settings.retryDelay = 5000ms;
    Downloader downloader({m_server->base(), m_second->base()}, settings);
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("object"), elapsed);
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.attempts, 2);
    QVERIFY2(elapsed < 1000, "the next mirror waited for a retry pause");
    // One missing object does not make the host worse for the rest.
    QCOMPARE(downloader.mirrorOrder(), (QList<QUrl>{m_server->base(), m_second->base()}));
    QVERIFY(fetch(downloader, get("other")).ok());
    QCOMPARE(m_server->hitCount("/other"), 1);
}

void TestNet::allMirrorsNotFound()
{
    Settings settings = quick();
    settings.retries = 3;
    Downloader downloader({m_server->base(), m_second->base()}, settings);
    const Outcome outcome = fetch(downloader, get("nowhere"));
    EXPECT_ERROR(outcome, NetError::NotFound);
    QCOMPARE(outcome.attempts, 2);
    QCOMPARE(m_server->hitCount("/nowhere") + m_second->hitCount("/nowhere"), 2);
}

void TestNet::parallelLimit()
{
    m_server->route("/slow", Script{.body = "s", .headerDelayMs = 200});
    Settings settings = quick();
    settings.parallel = 2;
    Downloader downloader({m_server->base()}, settings);
    QElapsedTimer clock;
    clock.start();
    std::vector<Request> requests(6, get("slow"));
    const std::vector<Outcome> outcomes = fetchAll(downloader, requests);
    for (const Outcome &outcome : outcomes)
        QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    qInfo("6 requests of 200 ms with parallel=2: at most %d at once, %lld ms in all", m_server->maxConcurrent(),
          clock.elapsed());
    QCOMPARE(m_server->maxConcurrent(), 2);
    QVERIFY(clock.elapsed() >= 3 * 200);
}

void TestNet::parallelBeyondQtPerHostLimit()
{
    // Qt opens at most six connections per host and access manager; with one
    // manager per slot, ten requests to one host really run at once, so none
    // sits in a hidden queue while its connect timer runs.
    m_server->route("/slow", Script{.body = "s", .headerDelayMs = 400});
    Settings settings = quick();
    settings.parallel = 10;
    settings.stallTimeout = 3000ms;
    Downloader downloader({m_server->base()}, settings);
    QElapsedTimer clock;
    clock.start();
    const std::vector<Outcome> outcomes = fetchAll(downloader, std::vector<Request>(10, get("slow")));
    for (const Outcome &outcome : outcomes)
        QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    qInfo("10 requests of 400 ms with parallel=10: at most %d at once, %lld ms in all", m_server->maxConcurrent(),
          clock.elapsed());
    QCOMPARE(m_server->maxConcurrent(), 10);
    QVERIFY(clock.elapsed() < 2 * 400);
}

void TestNet::fetchAllKeepsOrder()
{
    for (int i = 0; i < 5; ++i)
        m_server->route("/n" + QByteArray::number(i), Script{.body = QByteArray::number(i), .headerDelayMs = (5 - i) * 30});
    Settings settings = quick();
    settings.parallel = 5;
    Downloader downloader({m_server->base()}, settings);
    std::vector<Request> requests;
    for (int i = 0; i < 5; ++i)
        requests.push_back(get(qPrintable(QStringLiteral("n%1").arg(i))));
    const std::vector<Outcome> outcomes = fetchAll(downloader, requests);
    for (int i = 0; i < 5; ++i)
        QCOMPARE(outcomes[std::size_t(i)].body, QByteArray::number(i));
}

void TestNet::invalidRequests()
{
    Downloader none({}, quick());
    EXPECT_ERROR(fetch(none, get("x")), NetError::InvalidRequest);
    Downloader ftp({QUrl(QStringLiteral("ftp://127.0.0.1"))}, quick());
    EXPECT_ERROR(fetch(ftp, get("x")), NetError::InvalidRequest);

    Downloader downloader({m_server->base()}, quick());
    EXPECT_ERROR(fetch(downloader, get("")), NetError::InvalidRequest);
    EXPECT_ERROR(fetch(downloader, get("///")), NetError::InvalidRequest);
    EXPECT_ERROR(fetch(downloader, ranged("x", -1, 10)), NetError::InvalidRequest);
    EXPECT_ERROR(fetch(downloader, ranged("x", 0, 0)), NetError::InvalidRequest);
    EXPECT_ERROR(fetch(downloader, ranged("x", std::numeric_limits<qint64>::max(), 2)), NetError::InvalidRequest);
    Request both = ranged("x", 0, 10);
    both.expectedSize = 10;
    EXPECT_ERROR(fetch(downloader, both), NetError::InvalidRequest);
    Request negative = get("x");
    negative.maxBytes = -1;
    EXPECT_ERROR(fetch(downloader, negative), NetError::InvalidRequest);
    QCOMPARE(m_server->hitCount("/x"), 0);
}

// --- the speed floor -------------------------------------------------------

namespace {

// A floor of `perRequest` bytes per second for each request of quick()'s
// two (a line floor eight times that: at most eight shares are assumed).
Settings withFloor(qint64 perRequest, std::chrono::milliseconds window)
{
    Settings settings = quick();
    settings.minLineSpeed = perRequest * 8;
    settings.minSpeedWindow = window;
    return settings;
}

} // namespace

void TestNet::dribbleIsCutByTheSpeedFloor()
{
    // One byte every 250 ms with a 300 ms stall timeout: the stall timer
    // never fires, and 2 000 bytes would take 500 s. A floor of 100 B/s
    // over a 1 s window ends it after about a second.
    m_server->route("/dribble", Script{.body = randomBytes(2000), .trickleIntervalMs = 250, .trickleBytes = 1});
    Downloader downloader({m_server->base()}, withFloor(100, 1000ms));
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("dribble"), elapsed);
    EXPECT_ERROR(outcome, NetError::TooSlow);
    QCOMPARE(dispositionOf(NetError::TooSlow), Disposition::Retry);
    QVERIFY(demotesHost(NetError::TooSlow));
    QCOMPARE(nameOf(NetError::TooSlow), QStringLiteral("too-slow"));
    qInfo("a byte every 250 ms (stall timeout 300 ms), floor 100 B/s over 1 s: cut after %lld ms (%s)", elapsed,
          qPrintable(outcome.message));
    // The bound: the window and a tick of the floor's clock after the
    // headers; slack for a loaded sanitizer build.
    QVERIFY2(elapsed >= 1000 && elapsed < 4000, qPrintable(QString::number(elapsed)));

    // The same server without a floor is still running when the floor's
    // bound is long past.
    Settings off = quick();
    off.minLineSpeed = 0;
    Downloader unlimited({m_server->base()}, off);
    const RequestId id = unlimited.enqueue(get("dribble"));
    QTest::qWait(3000);
    QCOMPARE(unlimited.unfinished(), 1);
    unlimited.cancel(id);
}

void TestNet::dribblingMirrorGivesWayToTheNext()
{
    const QByteArray body = randomBytes(5000);
    m_server->route("/object", Script{.body = body, .trickleIntervalMs = 250, .trickleBytes = 1});
    m_second->route("/object", Script{.body = body});
    Settings settings = withFloor(100, 800ms);
    settings.retries = 1;
    Downloader downloader({m_server->base(), m_second->base()}, settings);
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.url.port(), m_second->base().port());
    QCOMPARE(outcome.history.size(), 1);
    QVERIFY2(outcome.history.front().contains(QLatin1String("too-slow")), qPrintable(outcome.history.front()));
    QCOMPARE(downloader.mirrorOrder(), (QList<QUrl>{m_second->base(), m_server->base()}));
}

void TestNet::slowSteadyLineIsNotCut()
{
    // 50 bytes every 100 ms, 500 B/s, five times the floor, for 3 s: three
    // whole windows judged, none cut.
    const QByteArray body = randomBytes(1500);
    m_server->route("/steady", Script{.body = body, .trickleIntervalMs = 100, .trickleBytes = 50});
    Downloader downloader({m_server->base()}, withFloor(100, 1000ms));
    qint64 elapsed = 0;
    const Outcome outcome = timed(downloader, get("steady"), elapsed);
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.attempts, 1);
    qInfo("1500 bytes at 500 B/s over %lld ms with a floor of 100 B/s per 1 s window: not cut", elapsed);
    QVERIFY(elapsed > 2500);
}

void TestNet::shortBodyBelowTheFloorIsNotCut()
{
    // 400 bytes at 500 B/s, half the floor of 1 000 B/s, after 250 ms of
    // silence before the headers: done in about a second, before a 2 s
    // window has passed, so its average is never judged; the wait for the
    // headers is the stall timer's.
    const QByteArray body = randomBytes(400);
    m_server->route("/short", Script{.body = body, .headerDelayMs = 250, .trickleIntervalMs = 100, .trickleBytes = 50});
    Downloader downloader({m_server->base()}, withFloor(1000, 2000ms));
    const Outcome outcome = fetch(downloader, get("short"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.attempts, 1);
}

// --- resuming --------------------------------------------------------------

namespace {

constexpr qint64 objectSize = 1'000'000;
const QByteArray etagOne = "\"5d41402abc4b2a76b9719d911017c592\"";
const QByteArray etagTwo = "\"7d793037a0760186574b0282f2f435e7\"";
const QByteArray modified = "Mon, 28 Sep 2026 16:32:31 GMT";
const QByteArray sentAt = "Mon, 30 Nov 2026 07:29:20 GMT";

Settings resuming()
{
    Settings settings = quick();
    settings.retries = 3;
    return settings;
}

// The answers to a path's requests without a Range header: the first breaks
// after `at` bytes, the rest are whole. Requests with a Range get `rest`.
void serveBroken(TestServer &server, const QByteArray &path, const Script &whole, qint64 at, const Script &rest)
{
    Script broken = whole;
    broken.sendBytes = at;
    server.route(path, QByteArray(), QList<Script>{broken, whole});
    server.route(path, rest);
}

// The requests that asked for a range, and those that did not, in order.
QList<Hit> withRange(const TestServer &server, const QByteArray &path)
{
    QList<Hit> found;
    for (const Hit &hit : server.hits(path))
        if (!hit.range.isEmpty())
            found.append(hit);
    return found;
}

// Whether a request without a Range came after the first one with a Range:
// the body was asked for from its start again.
bool startedAgain(const TestServer &server, const QByteArray &path, const QByteArray &firstRange = {})
{
    bool afterResume = false;
    for (const Hit &hit : server.hits(path)) {
        if (afterResume && hit.range == firstRange)
            return true;
        if (!hit.range.isEmpty() && hit.range != firstRange)
            afterResume = true;
    }
    return false;
}

} // namespace

void TestNet::validatorParsers()
{
    QVERIFY(isStrongEntityTag("\"abc\""));
    QVERIFY(isStrongEntityTag("\"\""));
    QVERIFY(isStrongEntityTag(etagOne));
    QVERIFY(!isStrongEntityTag("W/\"abc\""));
    QVERIFY(!isStrongEntityTag("abc"));
    QVERIFY(!isStrongEntityTag("\"a\"b\""));
    QVERIFY(!isStrongEntityTag("\"a b\""));
    QVERIFY(!isStrongEntityTag("\""));
    QCOMPARE(parseHttpDate("Sun, 06 Nov 1994 08:49:37 GMT"), std::optional<qint64>(784111777));
    QCOMPARE(parseHttpDate("Thu, 01 Jan 1970 00:00:00 GMT"), std::optional<qint64>(0));
    QCOMPARE(parseHttpDate(modified), std::optional<qint64>(1790613151));
    QVERIFY(!parseHttpDate("Mon, 06 Nov 1994 08:49:37 GMT")); // the wrong weekday
    QVERIFY(!parseHttpDate("Sunday, 06-Nov-94 08:49:37 GMT"));
    QVERIFY(!parseHttpDate("Sun Nov  6 08:49:37 1994"));
    QVERIFY(!parseHttpDate("Sun, 06 Nov 1994 08:49:37 UTC"));
    QVERIFY(!parseHttpDate("Sun, 31 Feb 1994 08:49:37 GMT"));
    QVERIFY(!parseHttpDate("Sun, 06 Nov 1994 24:00:00 GMT"));
    QVERIFY(isStrongLastModified(modified, sentAt));
    QVERIFY(isStrongLastModified("Mon, 30 Nov 2026 07:28:20 GMT", sentAt));
    QVERIFY(!isStrongLastModified("Mon, 30 Nov 2026 07:28:21 GMT", sentAt));
    QVERIFY(!isStrongLastModified(modified, ""));
}

void TestNet::resumeWholeObject_data()
{
    QTest::addColumn<qint64>("breakAt");
    QTest::addColumn<bool>("toFile");
    QTest::addColumn<bool>("withEtag");
    QTest::newRow("at 64 KiB, memory, ETag") << qint64(65536) << false << true;
    QTest::newRow("at 300 000, memory, Last-Modified") << qint64(300000) << false << false;
    QTest::newRow("one byte short, memory, ETag") << objectSize - 1 << false << true;
    QTest::newRow("at 500 000, file, ETag") << qint64(500000) << true << true;
    QTest::newRow("at 777 777, file, Last-Modified") << qint64(777777) << true << false;
}

void TestNet::resumeWholeObject()
{
    QFETCH(qint64, breakAt);
    QFETCH(bool, toFile);
    QFETCH(bool, withEtag);
    const QByteArray body = randomBytes(objectSize);
    Script whole{.body = body};
    if (withEtag)
        whole.etag = etagOne;
    else
        whole.lastModified = modified, whole.date = sentAt;
    serveBroken(*m_server, "/object", whole, breakAt, whole);
    QTemporaryDir dir;
    Request request = get("object");
    if (toFile)
        request.destination = dir.filePath(QStringLiteral("object"));
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, request);
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.attempts, 2);
    QCOMPARE(outcome.size, objectSize);
    QByteArray got = outcome.body;
    if (toFile) {
        QFile file(request.destination);
        QVERIFY(file.open(QIODevice::ReadOnly));
        got = file.readAll();
    }
    // The same bytes as a whole download, by MD5.
    QCOMPARE(md5Of(got), md5Of(body));
    const QList<Hit> resumed = withRange(*m_server, "/object");
    QCOMPARE(resumed.size(), 1);
    QCOMPARE(resumed[0].range, "bytes=" + QByteArray::number(breakAt) + '-' + QByteArray::number(objectSize - 1));
    QCOMPARE(resumed[0].ifRange, withEtag ? etagOne : modified);
    QVERIFY2(outcome.history.front().contains(QLatin1String("kept for the next attempt")), qPrintable(outcome.history.front()));
}

void TestNet::resumeRangeOfAnArchive_data()
{
    QTest::addColumn<qint64>("breakAt");
    QTest::newRow("near the start") << qint64(70000);
    QTest::newRow("in the middle") << qint64(200001);
    QTest::newRow("one byte short") << qint64(399999);
}

void TestNet::resumeRangeOfAnArchive()
{
    // 500 000 bytes of a 268 MB archive at their real offset; the request
    // is 400 000 of them, starting 100 bytes in. The resumed range must
    // start at the archive offset of the next byte and end where the
    // request's range ends.
    QFETCH(qint64, breakAt);
    const QByteArray slice = randomBytes(500000);
    const qint64 sliceAt = 268000000;
    const qint64 complete = 268435439;
    const qint64 offset = sliceAt + 100;
    const qint64 length = 400000;
    const QByteArray first = "bytes=" + QByteArray::number(offset) + '-' + QByteArray::number(offset + length - 1);
    const QByteArray rest = "bytes=" + QByteArray::number(offset + breakAt) + '-' + QByteArray::number(offset + length - 1);
    const Script archive{.body = slice, .bodyOffset = sliceAt, .completeLength = complete, .etag = etagOne};
    Script broken = archive;
    broken.sendBytes = breakAt;
    m_server->route("/archive", first, QList<Script>{broken, archive});
    m_server->route("/archive", archive);
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, ranged("archive", offset, length));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.attempts, 2);
    QCOMPARE(md5Of(outcome.body), md5Of(slice.mid(100, length)));
    const QList<Hit> hits = m_server->hits("/archive");
    QCOMPARE(hits.front().range, first);
    QCOMPARE(hits.back().range, rest);
    QCOMPARE(hits.back().ifRange, etagOne);
}

void TestNet::resumeAcrossMirrorsByLastModified()
{
    // Mirror A (with an ETag and a Last-Modified) breaks and is demoted;
    // mirror B is asked for the rest with the date, never with A's ETag,
    // which is A's own name for the object.
    const QByteArray body = randomBytes(objectSize);
    Script a{.body = body, .etag = etagOne, .lastModified = modified, .date = sentAt};
    a.sendBytes = 400000;
    m_server->route("/object", a);
    m_second->route("/object", Script{.body = body, .lastModified = modified, .date = sentAt});
    Downloader downloader({m_server->base(), m_second->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(md5Of(outcome.body), md5Of(body));
    QCOMPARE(m_second->hitCount("/object"), 1);
    QCOMPARE(m_second->hits("/object").front().range, QByteArray("bytes=400000-999999"));
    QCOMPARE(m_second->hits("/object").front().ifRange, modified);
}

void TestNet::resumeWithoutValidatorOnlyWhenProven()
{
    // No ETag, no Last-Modified: a body kept only in memory, with nothing
    // that proves it, starts again; one with an expected MD5 resumes
    // without If-Range, the MD5 being the judge.
    const QByteArray body = randomBytes(objectSize);
    serveBroken(*m_server, "/plain", Script{.body = body}, 300000, Script{.body = body});
    serveBroken(*m_server, "/proven", Script{.body = body}, 300000, Script{.body = body});
    Downloader downloader({m_server->base()}, resuming());
    const Outcome plain = fetch(downloader, get("plain"));
    QVERIFY2(plain.ok(), qPrintable(explain(plain)));
    QCOMPARE(plain.body, body);
    QCOMPARE(withRange(*m_server, "/plain").size(), 0);
    Request proven = get("proven");
    proven.expectedMd5 = md5Of(body);
    const Outcome resumed = fetch(downloader, proven);
    QVERIFY2(resumed.ok(), qPrintable(explain(resumed)));
    QCOMPARE(resumed.body, body);
    const QList<Hit> hits = withRange(*m_server, "/proven");
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits[0].range, QByteArray("bytes=300000-999999"));
    QCOMPARE(hits[0].ifRange, QByteArray());
}

void TestNet::ignoredRangeStartsTheObjectAgain()
{
    // The rest is asked for, the whole object comes with 200: it is taken
    // as the body from its first byte, not appended.
    const QByteArray body = randomBytes(objectSize);
    const Script whole{.body = body, .etag = etagOne};
    Script ignoring = whole;
    ignoring.honourRange = false;
    serveBroken(*m_server, "/object", whole, 300000, ignoring);
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.attempts, 2);
    QCOMPARE(withRange(*m_server, "/object").size(), 1);
    QCOMPARE(withRange(*m_server, "/object").front().range, QByteArray("bytes=300000-999999"));
    QVERIFY2(outcome.history.join(u'|').contains(QLatin1String("answered 200 to the rest of the body; starting again from byte 0")),
             qPrintable(outcome.history.join(u'|')));
}

void TestNet::ignoredRangeOfARangeStartsAgain()
{
    // For an archive range, a 200 is the whole archive: the rest is not
    // read, and the range is asked for again from its start, once.
    const QByteArray slice = randomBytes(500000);
    const Script archive{.body = slice, .etag = etagOne};
    Script broken = archive;
    broken.sendBytes = 250000;
    Script ignoring = archive;
    ignoring.honourRange = false;
    const QByteArray first = "bytes=1000-400999";
    m_server->route("/archive", first, QList<Script>{broken, archive});
    m_server->route("/archive", ignoring);
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, ranged("archive", 1000, 400000));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, slice.mid(1000, 400000));
    QCOMPARE(outcome.attempts, 3);
    const QList<Hit> hits = m_server->hits("/archive");
    QVERIFY(std::any_of(hits.begin(), hits.end(), [](const Hit &hit) { return hit.range == "bytes=251000-400999"; }));
    QVERIFY(startedAgain(*m_server, "/archive", first));
    QCOMPARE(hits.back().range, first);
    QCOMPARE(hits.back().ifRange, QByteArray());
}

void TestNet::wrongContentRangeStartsAgain()
{
    const QByteArray body = randomBytes(objectSize);
    const Script whole{.body = body, .etag = etagOne};
    Script wrong = whole;
    wrong.contentRange = QByteArray("bytes 299999-999999/1000000");
    serveBroken(*m_server, "/object", whole, 300000, wrong);
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(outcome.attempts, 3);
    QVERIFY(startedAgain(*m_server, "/object"));
    QVERIFY2(outcome.history.join(u'|').contains(QLatin1String("sent Content-Range 'bytes 299999-999999/1000000'")),
             qPrintable(outcome.history.join(u'|')));
}

void TestNet::unsatisfiableRestStartsAgain()
{
    const QByteArray body = randomBytes(objectSize);
    serveBroken(*m_server, "/object", Script{.body = body, .etag = etagOne}, 300000, Script{.status = 416});
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QVERIFY(startedAgain(*m_server, "/object"));
}

void TestNet::changedObjectIsNeverGlued()
{
    // The object changed between the attempts and the server knows (its
    // ETag differs from the If-Range): the new object comes whole.
    const QByteArray before = randomBytes(objectSize);
    QByteArray after = before;
    after.replace(600000, 4, "new!");
    serveBroken(*m_server, "/object", Script{.body = before, .etag = etagOne}, 300000, Script{.body = after, .etag = etagTwo});
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(md5Of(outcome.body), md5Of(after));
    QCOMPARE(withRange(*m_server, "/object").front().ifRange, etagOne);
}

void TestNet::changedObjectBehindAnIgnoredIfRange()
{
    // A server that ignores If-Range sends the rest of the new object with
    // 206; its ETag gives it away, and the body starts again rather than
    // gluing the two.
    const QByteArray before = randomBytes(objectSize);
    QByteArray after = before;
    after.replace(600000, 4, "new!");
    const Script careless{.body = after, .etag = etagTwo, .honourIfRange = false};
    serveBroken(*m_server, "/object", Script{.body = before, .etag = etagOne}, 300000, careless);
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(md5Of(outcome.body), md5Of(before));
    QVERIFY(startedAgain(*m_server, "/object"));
    QVERIFY2(outcome.history.join(u'|').contains(QLatin1String("sent ETag")), qPrintable(outcome.history.join(u'|')));
}

void TestNet::changedObjectWithoutValidatorFailsItsMd5()
{
    // No validator, so the rest of a changed object is glued; the MD5 of
    // the whole body refuses it, and the retry starts from the first byte.
    const QByteArray before = randomBytes(objectSize);
    QByteArray after = before;
    after.replace(600000, 4, "new!");
    serveBroken(*m_server, "/object", Script{.body = before}, 300000, Script{.body = after});
    Request request = get("object");
    request.expectedMd5 = md5Of(before);
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, request);
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, before);
    QCOMPARE(withRange(*m_server, "/object").size(), 1);
    QCOMPARE(withRange(*m_server, "/object").front().range, QByteArray("bytes=300000-999999"));
    QVERIFY(startedAgain(*m_server, "/object"));
    QVERIFY(outcome.history.at(1).contains(QLatin1String("mismatch")));
}

void TestNet::smallBodyStartsAgain()
{
    // Below resumeMinBytes the retry asks for the whole object.
    const QByteArray body = randomBytes(objectSize);
    serveBroken(*m_server, "/object", Script{.body = body, .etag = etagOne}, 30000, Script{.body = body});
    Downloader downloader({m_server->base()}, resuming());
    const Outcome outcome = fetch(downloader, get("object"));
    QVERIFY2(outcome.ok(), qPrintable(explain(outcome)));
    QCOMPARE(outcome.body, body);
    QCOMPARE(withRange(*m_server, "/object").size(), 0);
}

QTEST_GUILESS_MAIN(TestNet)
#include "tst_net.moc"
