// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the release check (src/releasecheck): version numbers and their
// order, the project's address, answers of the latest release (shaped like
// the example in GitHub's REST API documentation, "Get the latest release",
// https://docs.github.com/en/rest/releases/releases#get-the-latest-release,
// and hostile ones), the record and its once-a-day rule on a clock turned
// by hand, and the check itself against the local server of the download
// tests. Nothing here reaches the network.

#include "checkrecord.h"
#include "releasewatch.h"
#include "tavernrelease.h"
#include "testserver.h"
#include "version.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <tuple>

using namespace tavern;
using namespace tavern::releasecheck;
using tavern::test::Script;
using tavern::test::TestServer;

namespace {

const QByteArray latestPath = "/repos/VkareGit/tavern/releases/latest";

ProjectAddress project()
{
    return *parseProjectAddress(QStringLiteral("https://github.com/VkareGit/tavern"));
}

// An answer shaped like GitHub's, trimmed to the fields that matter and a
// few that do not.
QByteArray answer(const QJsonValue &tag, const QJsonValue &page = QStringLiteral("default"), const QJsonObject &extra = {})
{
    QJsonObject object{{"url", "https://api.github.com/repos/VkareGit/tavern/releases/1"},
                       {"id", 1},
                       {"name", "Tavern"},
                       {"body", "What changed."},
                       {"draft", false},
                       {"prerelease", false},
                       {"assets", QJsonArray{}}};
    if (!tag.isUndefined())
        object.insert("tag_name", tag);
    if (page == QJsonValue(QStringLiteral("default")))
        object.insert("html_url", "https://github.com/VkareGit/tavern/releases/tag/" + tag.toString());
    else if (!page.isUndefined())
        object.insert("html_url", page);
    for (auto it = extra.begin(); it != extra.end(); ++it)
        object.insert(it.key(), it.value());
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

net::Settings quickNetwork()
{
    net::Settings settings = checkNetwork();
    settings.connectTimeout = std::chrono::milliseconds(2000);
    settings.stallTimeout = std::chrono::milliseconds(2000);
    settings.retryDelay = std::chrono::milliseconds(10);
    settings.maxRetryDelay = std::chrono::milliseconds(10);
    return settings;
}

// A watch on the local server, with a clock the test turns.
struct Watched {
    TestServer server;
    QTemporaryDir state;
    QDateTime now = QDateTime(QDate(2026, 11, 30), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<ReleaseWatch> watch;

    explicit Watched(std::chrono::milliseconds startDelay = std::chrono::milliseconds(0))
    {
        if (!server.listen())
            qFatal("test server did not start");
        make(startDelay);
    }

    void make(std::chrono::milliseconds startDelay = std::chrono::milliseconds(0))
    {
        ReleaseWatch::Options options;
        options.check.project = project();
        options.check.apiBase = server.base();
        options.check.network = quickNetwork();
        options.recordPath = state.filePath("tavern/release-check.json");
        options.running = ReleaseVersion{0, 1, 0};
        options.clock = [this] { return now; };
        options.startDelay = startDelay;
        options.busyDelay = std::chrono::milliseconds(20);
        // Looks at the clock often, so a turned clock counts at once.
        options.longestSleep = std::chrono::milliseconds(20);
        watch = std::make_unique<ReleaseWatch>(std::move(options));
    }

    // Waits until `count` checks have ended.
    bool finished(QSignalSpy &spy, int count)
    {
        return QTest::qWaitFor([&] { return spy.count() >= count; }, 5000);
    }

    CheckRecord onDisk() const { return loadCheckRecord(state.filePath("tavern/release-check.json")); }
};

// The environment of a tavern command: a home of its own, nothing of the
// session's.
QProcessEnvironment throwawayHome(const QTemporaryDir &home)
{
    QProcessEnvironment environment;
    environment.insert("HOME", home.path());
    environment.insert("XDG_CONFIG_HOME", home.filePath("config"));
    environment.insert("XDG_STATE_HOME", home.filePath("state"));
    environment.insert("XDG_DATA_HOME", home.filePath("data"));
    environment.insert("XDG_CACHE_HOME", home.filePath("cache"));
    environment.insert("PATH", "/usr/bin:/bin");
    environment.insert("QT_QPA_PLATFORM", "offscreen");
    return environment;
}

// A server that keeps the raw request, to see every header sent.
struct RawServer {
    QTcpServer server;
    QByteArray request;

    RawServer()
    {
        if (!server.listen(QHostAddress::LocalHost))
            qFatal("raw server did not start");
        QObject::connect(&server, &QTcpServer::newConnection, [this] {
            QTcpSocket *socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n"))
                    return;
                const QByteArray body = answer(QStringLiteral("v0.1.0"));
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size())
                              + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
    }
    QUrl base() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort())); }
};

} // namespace

class ReleaseCheckTests : public QObject {
    Q_OBJECT

private slots:
    void versionsAreRead_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("valid");
        QTest::newRow("plain") << "0.1.0" << true;
        QTest::newRow("large") << "999999.999999.999999" << true;
        QTest::newRow("too large") << "1000000.0.0" << false;
        QTest::newRow("two parts") << "0.1" << false;
        QTest::newRow("four parts") << "0.1.0.0" << false;
        QTest::newRow("leading zero") << "01.1.0" << false;
        QTest::newRow("pre-release") << "0.2.0-rc.1" << false;
        QTest::newRow("build") << "0.2.0+20261130" << false;
        QTest::newRow("tag") << "v0.2.0" << false;
        QTest::newRow("space") << " 0.2.0" << false;
        QTest::newRow("empty part") << "0..1" << false;
        QTest::newRow("sign") << "+1.0.0" << false;
        QTest::newRow("other digits") << QString::fromUtf8("\xd9\xa1.0.0") << false;
        QTest::newRow("fullwidth digits") << QString::fromUtf8("\xef\xbc\x91.0.0") << false;
        QTest::newRow("empty") << "" << false;
        QTest::newRow("overflow") << "4294967296.0.0" << false;
    }

    void versionsAreRead()
    {
        QFETCH(QString, text);
        QFETCH(bool, valid);
        const auto version = parseVersion(text);
        QCOMPARE(version.has_value(), valid);
        if (valid)
            QCOMPARE(version->text(), text);
        QCOMPARE(parseTag(u'v' + text).has_value(), valid);
        if (!text.startsWith(u'v'))
            QVERIFY(!parseTag(text).has_value());
        QVERIFY(!parseTag(u'V' + text).has_value());
    }

    void versionsCompareNumerically()
    {
        const auto v = [](const char *text) { return *parseVersion(QString::fromLatin1(text)); };
        QVERIFY(v("0.10.0") > v("0.9.0"));
        QVERIFY(v("0.9.10") > v("0.9.9"));
        QVERIFY(v("1.0.0") > v("0.99.99"));
        QVERIFY(v("0.2.0") > v("0.1.99"));
        QVERIFY(v("0.1.0") == v("0.1.0"));
        QVERIFY(!(v("0.1.0") < v("0.1.0")));
        QCOMPARE(v("0.10.0").tag(), QStringLiteral("v0.10.0"));
    }

    void theProgramsOwnVersionIsARelease()
    {
        QCOMPARE(runningVersion().text(), QString::fromLatin1(tavern::version));
        QCOMPARE(checkNetwork().userAgent, "Tavern/" + QByteArray(tavern::version));
    }

    void projectAddresses_data()
    {
        QTest::addColumn<QString>("address");
        QTest::addColumn<bool>("valid");
        QTest::newRow("plain") << "https://github.com/VkareGit/tavern" << true;
        QTest::newRow("dots and dashes") << "https://github.com/some-one/tavern.app_2" << true;
        QTest::newRow("http") << "http://github.com/VkareGit/tavern" << false;
        QTest::newRow("trailing slash") << "https://github.com/VkareGit/tavern/" << false;
        QTest::newRow("one part") << "https://github.com/VkareGit" << false;
        QTest::newRow("three parts") << "https://github.com/VkareGit/tavern/releases" << false;
        QTest::newRow("dot dot") << "https://github.com/../tavern" << false;
        QTest::newRow("port") << "https://github.com:8443/VkareGit/tavern" << false;
        QTest::newRow("user") << "https://me@github.com/VkareGit/tavern" << false;
        QTest::newRow("query") << "https://github.com/VkareGit/tavern?x=1" << false;
        QTest::newRow("fragment") << "https://github.com/VkareGit/tavern#top" << false;
        QTest::newRow("encoded") << "https://github.com/Vkare%2FGit/tavern" << false;
        QTest::newRow("space") << "https://github.com/Vkare Git/tavern" << false;
        QTest::newRow("empty") << "" << false;
    }

    void projectAddresses()
    {
        QFETCH(QString, address);
        QFETCH(bool, valid);
        const auto parsed = parseProjectAddress(address);
        QCOMPARE(parsed.ok(), valid);
    }

    void theAddressComesFromTheProjectFile()
    {
        // The one place that holds it; the program was built with that line.
        QFile file(QStringLiteral(TAVERN_SOURCE_ROOT "/packaging/project.env"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QString line;
        for (const QByteArray &each : file.readAll().split('\n'))
            if (each.startsWith("TAVERN_REPOSITORY_URL="))
                line = QString::fromUtf8(each.mid(int(sizeof "TAVERN_REPOSITORY_URL=") - 1)).trimmed();
        QVERIFY(!line.isEmpty());
        QCOMPARE(builtInProject().page.toString(), line);
        const ProjectAddress &built = builtInProject();
        QCOMPARE(latestReleasePath(built), QStringLiteral("repos/%1/%2/releases/latest").arg(built.account, built.repository));
    }

    void pagesAndRequests()
    {
        QCOMPARE(releasePage(project(), ReleaseVersion{0, 10, 0}).toString(),
                 QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.10.0"));
        QCOMPARE(latestReleasePath(project()), QStringLiteral("repos/VkareGit/tavern/releases/latest"));
        const net::Request request = latestReleaseRequest(project());
        QCOMPARE(request.maxBytes, maxAnswerBytes);
        QVERIFY(request.destination.isEmpty() && !request.sink && !request.range);
    }

    void onlyHttpsOrTheLoopback_data()
    {
        QTest::addColumn<QString>("base");
        QTest::addColumn<bool>("allowed");
        QTest::newRow("github") << "https://api.github.com" << true;
        QTest::newRow("loopback v4") << "http://127.0.0.1:8080" << true;
        QTest::newRow("loopback v6") << "http://[::1]:8080" << true;
        QTest::newRow("localhost") << "http://localhost:8080" << true;
        QTest::newRow("plain http") << "http://api.github.com" << false;
        QTest::newRow("lan") << "http://192.168.1.2" << false;
        QTest::newRow("ftp") << "ftp://api.github.com" << false;
        QTest::newRow("user") << "https://me:secret@api.github.com" << false;
        QTest::newRow("nothing") << "" << false;
    }

    void onlyHttpsOrTheLoopback()
    {
        QFETCH(QString, base);
        QFETCH(bool, allowed);
        QCOMPARE(apiBaseAllowed(QUrl(base)), allowed);
    }

    void aGoodAnswer()
    {
        const auto latest = parseLatestRelease(answer(QStringLiteral("v0.10.0")), project());
        QVERIFY(latest.ok());
        QCOMPARE(latest->version, (std::optional<ReleaseVersion>(ReleaseVersion{0, 10, 0})));
        QCOMPARE(latest->page.toString(), QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.10.0"));
        QVERIFY(latest->pageConfirmed);
        // No html_url at all: the page is built all the same.
        const auto bare = parseLatestRelease(answer(QStringLiteral("v0.2.0"), QJsonValue::Undefined), project());
        QVERIFY(bare.ok() && bare->version && !bare->pageConfirmed);
        QCOMPARE(bare->page.toString(), QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.2.0"));
    }

    void aHostilePageIsNeverUsed_data()
    {
        QTest::addColumn<QJsonValue>("page");
        const QString release = QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.2.0");
        QTest::newRow("other host") << QJsonValue("https://evil.example/VkareGit/tavern/releases/tag/v0.2.0");
        QTest::newRow("user part") << QJsonValue("https://github.com@evil.example/VkareGit/tavern/releases/tag/v0.2.0");
        QTest::newRow("other project") << QJsonValue("https://github.com/someone/tavern/releases/tag/v0.2.0");
        QTest::newRow("other release") << QJsonValue("https://github.com/VkareGit/tavern/releases/tag/v0.1.0");
        QTest::newRow("climbs out") << QJsonValue(release + "/../../../../someone/else");
        QTest::newRow("encoded climb") << QJsonValue("https://github.com/VkareGit/tavern/releases/tag/%2E%2E/v0.2.0");
        QTest::newRow("plain http") << QJsonValue("http://github.com/VkareGit/tavern/releases/tag/v0.2.0");
        QTest::newRow("script") << QJsonValue("javascript:alert(1)");
        QTest::newRow("file") << QJsonValue("file:///etc/passwd");
        QTest::newRow("query") << QJsonValue(release + "?next=https://evil.example");
        QTest::newRow("fragment") << QJsonValue(release + "#x");
        QTest::newRow("port") << QJsonValue("https://github.com:444/VkareGit/tavern/releases/tag/v0.2.0");
        QTest::newRow("line break") << QJsonValue(release + "\nhttps://evil.example");
        QTest::newRow("long") << QJsonValue(release + "/" + QString(5000, u'a'));
        QTest::newRow("number") << QJsonValue(12);
        QTest::newRow("object") << QJsonValue(QJsonObject{{"href", release}});
        QTest::newRow("null") << QJsonValue(QJsonValue::Null);
    }

    void aHostilePageIsNeverUsed()
    {
        QFETCH(QJsonValue, page);
        const auto latest = parseLatestRelease(answer(QStringLiteral("v0.2.0"), page), project());
        QVERIFY(latest.ok());
        QVERIFY(!latest->pageConfirmed);
        QCOMPARE(latest->page.toString(), QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.2.0"));
    }

    void brokenAnswersAreRefused_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("kind");
        QTest::newRow("not JSON") << QByteArray("<html>rate limited</html>") << int(ErrorKind::Malformed);
        QTest::newRow("array") << QByteArray("[{\"tag_name\": \"v0.2.0\"}]") << int(ErrorKind::Malformed);
        QTest::newRow("string") << QByteArray("\"v0.2.0\"") << int(ErrorKind::Malformed);
        QTest::newRow("empty") << QByteArray() << int(ErrorKind::Malformed);
        QTest::newRow("no tag") << answer(QJsonValue::Undefined, QJsonValue::Undefined) << int(ErrorKind::Malformed);
        QTest::newRow("tag number") << answer(QJsonValue(2), QJsonValue::Undefined) << int(ErrorKind::Malformed);
        QTest::newRow("tag array") << answer(QJsonArray{"v0.2.0"}, QJsonValue::Undefined) << int(ErrorKind::Malformed);
        QTest::newRow("tag null") << answer(QJsonValue::Null, QJsonValue::Undefined) << int(ErrorKind::Malformed);
        QTest::newRow("draft text") << answer(QStringLiteral("v0.2.0"), QStringLiteral("default"), {{"draft", "no"}})
                                    << int(ErrorKind::Malformed);
        QTest::newRow("prerelease number") << answer(QStringLiteral("v0.2.0"), QStringLiteral("default"), {{"prerelease", 0}})
                                           << int(ErrorKind::Malformed);
        // GitHub's "message" answer to a refused request.
        QTest::newRow("refusal") << QByteArray("{\"message\":\"API rate limit exceeded\",\"documentation_url\":\"https:\\/\\/docs.github.com\"}")
                                 << int(ErrorKind::Malformed);
        QByteArray huge = answer(QStringLiteral("v0.2.0"), QStringLiteral("default"), {{"body", QString(300 * 1024, u'x')}});
        QTest::newRow("huge") << huge << int(ErrorKind::TooLarge);
    }

    void brokenAnswersAreRefused()
    {
        QFETCH(QByteArray, body);
        QFETCH(int, kind);
        const auto latest = parseLatestRelease(body, project());
        QVERIFY(!latest.ok());
        QCOMPARE(int(latest.error().kind), kind);
    }

    void preReleasesAreNotOffered_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("pre-release tag") << answer(QStringLiteral("v0.2.0-rc.1"));
        QTest::newRow("build tag") << answer(QStringLiteral("v0.2.0+1"));
        QTest::newRow("marked pre-release") << answer(QStringLiteral("v0.2.0"), QStringLiteral("default"), {{"prerelease", true}});
        QTest::newRow("marked draft") << answer(QStringLiteral("v0.2.0"), QStringLiteral("default"), {{"draft", true}});
        QTest::newRow("another tag form") << answer(QStringLiteral("release-2"));
        QTest::newRow("two numbers") << answer(QStringLiteral("v0.2"));
    }

    void preReleasesAreNotOffered()
    {
        QFETCH(QByteArray, body);
        const auto latest = parseLatestRelease(body, project());
        QVERIFY(latest.ok());
        QVERIFY(!latest->version);
        QVERIFY(!latest->notOffered.isEmpty());
        CheckRecord record;
        record.latest = ReleaseVersion{0, 3, 0};
        // A good answer with nothing offered forgets the earlier one.
        QVERIFY(!afterAnswer(record, *latest, QDateTime::currentDateTimeUtc()).latest);
    }

    void theRecordRoundTrips()
    {
        CheckRecord record;
        record.lastAttempt = QDateTime(QDate(2026, 11, 30), QTime(12, 0, 1), QTimeZone::UTC);
        record.failures = 3;
        record.latest = ReleaseVersion{0, 10, 0};
        record.dismissed = ReleaseVersion{0, 9, 0};
        const auto back = parseCheckRecord(serializeCheckRecord(record));
        QVERIFY(back.ok());
        QCOMPARE(*back, record);
        QVERIFY(parseCheckRecord(serializeCheckRecord(CheckRecord{})).ok());
    }

    void aBrokenRecordIsNoRecord_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("not JSON") << QByteArray("{");
        QTest::newRow("no format") << QByteArray(R"({"failures": 0})");
        QTest::newRow("other format") << QByteArray(R"({"format": 2})");
        QTest::newRow("local time") << QByteArray(R"({"format": 1, "lastAttempt": "2026-11-30T12:00:00"})");
        QTest::newRow("offset") << QByteArray(R"({"format": 1, "lastAttempt": "2026-11-30T12:00:00+01:00"})");
        QTest::newRow("milliseconds") << QByteArray(R"({"format": 1, "lastAttempt": "2026-11-30T12:00:00.500Z"})");
        QTest::newRow("negative failures") << QByteArray(R"({"format": 1, "failures": -1})");
        QTest::newRow("fractional failures") << QByteArray(R"({"format": 1, "failures": 1.5})");
        QTest::newRow("bad latest") << QByteArray(R"({"format": 1, "latest": "0.2"})");
        QTest::newRow("latest number") << QByteArray(R"({"format": 1, "latest": 2})");
        QTest::newRow("large") << QByteArray(R"({"format": 1, "x": ")") + QByteArray(5000, 'x') + "\"}";
    }

    void aBrokenRecordIsNoRecord()
    {
        QFETCH(QByteArray, bytes);
        QVERIFY(!parseCheckRecord(bytes).ok());
        QTemporaryDir dir;
        QFile file(dir.filePath("release-check.json"));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        QString why;
        QCOMPARE(loadCheckRecord(file.fileName(), &why), CheckRecord{});
        QVERIFY(!why.isEmpty());
        // A missing file is no record and nothing to say.
        QCOMPARE(loadCheckRecord(dir.filePath("none.json"), &why), CheckRecord{});
        QVERIFY(why.isEmpty());
    }

    void theRecordLivesInTheStateDirectory()
    {
        QTemporaryDir dir;
        const QByteArray saved = qgetenv("XDG_STATE_HOME");
        qputenv("XDG_STATE_HOME", dir.path().toUtf8());
        QCOMPARE(defaultRecordPath(), dir.path() + "/tavern/release-check.json");
        qputenv("XDG_STATE_HOME", "relative/state");
        QVERIFY(defaultRecordPath().endsWith("/.local/state/tavern/release-check.json"));
        qputenv("XDG_STATE_HOME", saved);
        // Saving makes the directory, for the person alone.
        CheckRecord record;
        record.failures = 1;
        QCOMPARE(saveCheckRecord(dir.filePath("tavern/release-check.json"), record), QString());
        QCOMPARE(QFileInfo(dir.filePath("tavern")).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
        QCOMPARE(loadCheckRecord(dir.filePath("tavern/release-check.json")), record);
    }

    void atMostOnceADayAndLongerAfterFailures()
    {
        const QDateTime now(QDate(2026, 11, 30), QTime(12, 0), QTimeZone::UTC);
        CheckRecord record;
        QCOMPARE(nextCheckDue(record, now), now);
        record = afterAnswer(record, LatestRelease{}, now);
        QCOMPARE(nextCheckDue(record, now), now.addDays(1));
        QCOMPARE(nextCheckDue(record, now.addSecs(3600)), now.addDays(1));
        const int expectedDays[] = {1, 2, 4, 7, 7, 7};
        CheckRecord failing = record;
        for (const int days : expectedDays) {
            failing = afterFailure(failing, now);
            QCOMPARE(nextCheckDue(failing, now), now.addDays(days));
        }
        // A good answer starts the count again.
        QCOMPARE(nextCheckDue(afterAnswer(failing, LatestRelease{}, now), now), now.addDays(1));
        // A last attempt in the future: the clock was set back.
        QCOMPARE(nextCheckDue(record, now.addDays(-3)), now.addDays(-3));
    }

    void whatIsOffered()
    {
        const ReleaseVersion running{0, 1, 0};
        CheckRecord record;
        QVERIFY(!versionToOffer(record, running));
        record.latest = ReleaseVersion{0, 1, 0};
        QVERIFY(!versionToOffer(record, running));
        record.latest = ReleaseVersion{0, 0, 9};
        QVERIFY(!versionToOffer(record, running));
        record.latest = ReleaseVersion{0, 10, 0};
        QCOMPARE(versionToOffer(record, running), record.latest);
        record.dismissed = ReleaseVersion{0, 10, 0};
        QVERIFY(!versionToOffer(record, running));
        record.latest = ReleaseVersion{0, 11, 0};
        QCOMPARE(versionToOffer(record, running), record.latest);
    }

    void theRequestNamesNobody()
    {
        RawServer raw;
        CheckSettings settings;
        settings.project = project();
        settings.apiBase = raw.base();
        settings.network = quickNetwork();
        const auto latest = checkNow(settings);
        QVERIFY2(latest.ok(), latest.ok() ? "" : qPrintable(latest.error().message));
        QVERIFY(!latest->version || *latest->version == (ReleaseVersion{0, 1, 0}));
        const QList<QByteArray> lines = raw.request.split('\n');
        QCOMPARE(lines.value(0).trimmed(), QByteArray("GET " + latestPath + " HTTP/1.1"));
        QStringList names;
        for (const QByteArray &line : lines.mid(1)) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.isEmpty())
                break;
            const qsizetype colon = trimmed.indexOf(':');
            const QByteArray name = trimmed.left(colon).toLower();
            const QByteArray value = trimmed.mid(colon + 1).trimmed();
            names << QString::fromLatin1(name);
            if (name == "user-agent")
                QCOMPARE(value, "Tavern/" + QByteArray(tavern::version));
            if (name == "accept-language")
                QCOMPARE(value, QByteArray("en"));
        }
        names.sort();
        qInfo().noquote() << "headers sent:" << names.join(u' ');
        // Only these: no cookie, no login, nothing that names the person
        // or the install.
        for (const QString &name : names)
            QVERIFY2(QStringList({"accept-encoding", "accept-language", "cache-control", "connection", "host", "pragma", "user-agent"}).contains(name),
                     qPrintable("unexpected header " + name));
        QVERIFY(names.contains("user-agent"));
    }

    void checkingOnRequest()
    {
        TestServer server;
        QVERIFY(server.listen());
        server.route(latestPath, Script{200, answer(QStringLiteral("v0.10.0"))});
        CheckSettings settings;
        settings.project = project();
        settings.apiBase = server.base();
        settings.network = quickNetwork();
        auto latest = checkNow(settings);
        QVERIFY(latest.ok());
        QCOMPARE(latest->version->text(), QStringLiteral("0.10.0"));
        // Plain http elsewhere than the loopback is never asked.
        settings.apiBase = QUrl("http://api.github.com");
        latest = checkNow(settings);
        QVERIFY(!latest.ok());
        QCOMPARE(latest.error().kind, ErrorKind::Unsupported);
        QCOMPARE(server.hitCount(latestPath), 1);
    }

    void theWatchAsksOnceADay()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        QSignalSpy offered(w.watch.get(), &ReleaseWatch::offeredChanged);
        w.watch->start();
        QVERIFY(w.finished(finished, 1));
        QCOMPARE(finished.at(0).at(0).toBool(), true);
        QCOMPARE(w.watch->offered(), (std::optional<ReleaseVersion>(ReleaseVersion{0, 2, 0})));
        QCOMPARE(w.watch->offeredPage().toString(), QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.2.0"));
        QCOMPARE(offered.count(), 1);
        QCOMPARE(w.onDisk().lastAttempt, w.now);
        QCOMPARE(w.onDisk().latest, w.watch->offered());

        // The timer wakes every 20 ms; nothing more is asked the same day.
        w.now = w.now.addSecs(23 * 3600 + 59 * 60);
        QTest::qWait(150);
        QCOMPARE(w.server.hitCount(latestPath), 1);
        w.now = w.now.addSecs(60);
        QVERIFY(w.finished(finished, 2));
        QCOMPARE(w.server.hitCount(latestPath), 2);

        // A new start the next hour asks nothing: the record says when.
        w.now = w.now.addSecs(3600);
        w.make();
        QSignalSpy again(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        QCOMPARE(w.watch->offered()->text(), QStringLiteral("0.2.0"));
        QTest::qWait(150);
        QCOMPARE(again.count(), 0);
        QCOMPARE(w.server.hitCount(latestPath), 2);
    }

    void nothingInTheFirstMoments()
    {
        Watched w(std::chrono::milliseconds(400));
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        QElapsedTimer clock;
        clock.start();
        w.watch->start();
        QTest::qWait(200);
        QCOMPARE(w.server.hitCount(latestPath), 0);
        QVERIFY(w.finished(finished, 1));
        QVERIFY(clock.elapsed() >= 400);
    }

    void aFailureIsSilentAndWaitsLonger_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("server error") << 500 << QByteArray("oops");
        QTest::newRow("rate limited") << 403 << QByteArray(R"({"message":"API rate limit exceeded"})");
        QTest::newRow("not found") << 404 << QByteArray(R"({"message":"Not Found"})");
        QTest::newRow("garbage") << 200 << QByteArray("<html></html>");
        QTest::newRow("huge") << 200 << answer(QStringLiteral("v0.3.0"), QStringLiteral("default"), {{"body", QString(400 * 1024, u'x')}});
    }

    void aFailureIsSilentAndWaitsLonger()
    {
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        Watched w;
        // Known from an earlier good check, two days ago.
        CheckRecord earlier;
        earlier.lastAttempt = w.now.addDays(-2);
        earlier.latest = ReleaseVersion{0, 2, 0};
        QCOMPARE(saveCheckRecord(w.state.filePath("tavern/release-check.json"), earlier), QString());
        w.make();
        w.server.route(latestPath, Script{status, body});
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        QSignalSpy offered(w.watch.get(), &ReleaseWatch::offeredChanged);
        w.watch->start();
        QVERIFY(w.finished(finished, 1));
        QCOMPARE(finished.at(0).at(0).toBool(), false);
        // What was known stays known; the failure changes nothing shown.
        QCOMPARE(w.watch->offered()->text(), QStringLiteral("0.2.0"));
        QCOMPARE(offered.count(), 1);
        QCOMPARE(w.onDisk().failures, 1);
        QCOMPARE(w.onDisk().latest, earlier.latest);
        QCOMPARE(w.watch->nextCheck(), w.now.addDays(1));
        // The next failure a day later waits two days.
        w.now = w.now.addDays(1);
        QVERIFY(w.finished(finished, 2));
        QCOMPARE(w.onDisk().failures, 2);
        QCOMPARE(w.watch->nextCheck(), w.now.addDays(2));
        w.now = w.now.addDays(1);
        QTest::qWait(100);
        QCOMPARE(finished.count(), 2);
    }

    void aDeadServerIsSilentToo()
    {
        Watched w;
        ReleaseWatch::Options options;
        // A port nothing listens on: refused at once.
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const quint16 port = closed.serverPort();
        closed.close();
        options.check.project = project();
        options.check.apiBase = QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port));
        options.check.network = quickNetwork();
        options.recordPath = w.state.filePath("tavern/release-check.json");
        options.clock = [&w] { return w.now; };
        options.startDelay = std::chrono::milliseconds(0);
        ReleaseWatch watch(std::move(options));
        QSignalSpy finished(&watch, &ReleaseWatch::checkFinished);
        watch.start();
        QVERIFY(w.finished(finished, 1));
        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QVERIFY(!watch.offered());
        QCOMPARE(w.onDisk().failures, 1);
    }

    void notNowWaitsForTheNextVersion()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        QVERIFY(w.finished(finished, 1));
        QVERIFY(w.watch->offered());
        w.watch->dismiss();
        QVERIFY(!w.watch->offered());
        QCOMPARE(w.onDisk().dismissed, (std::optional<ReleaseVersion>(ReleaseVersion{0, 2, 0})));
        // The same version the next day: still not offered.
        w.now = w.now.addDays(1);
        QVERIFY(w.finished(finished, 2));
        QVERIFY(!w.watch->offered());
        // A newer one is.
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.3.0"))});
        w.now = w.now.addDays(1);
        QVERIFY(w.finished(finished, 3));
        QCOMPARE(w.watch->offered()->text(), QStringLiteral("0.3.0"));
    }

    void aBusyWindowIsNotDisturbed()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        bool busy = true;
        w.watch->setBusy([&busy] { return busy; });
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        QTest::qWait(150);
        QCOMPARE(w.server.hitCount(latestPath), 0);
        busy = false;
        QVERIFY(w.finished(finished, 1));
    }

    void switchedOffItAsksNothing()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        w.watch->setEnabled(false);
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        w.now = w.now.addDays(3);
        QTest::qWait(150);
        QCOMPARE(w.server.hitCount(latestPath), 0);
        QVERIFY(!w.watch->record().lastAttempt.isValid());
        w.watch->setEnabled(true);
        QVERIFY(w.finished(finished, 1));
    }

    void theCommandSaysWhatIsNewer_data()
    {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("exit");
        QTest::addColumn<QString>("latest");
        const QString running = QString::fromLatin1(tavern::version);
        const auto v = *parseVersion(running);
        const ReleaseVersion next{v.major, v.minor + 1, 0};
        const ReleaseVersion earlier{v.major, v.minor, v.patch};
        QTest::newRow("newer") << 200 << answer(next.tag()) << 3 << next.text();
        QTest::newRow("newer, hostile page") << 200 << answer(next.tag(), QJsonValue("https://evil.example/tavern.AppImage")) << 3 << next.text();
        QTest::newRow("this one") << 200 << answer(earlier.tag()) << 0 << earlier.text();
        QTest::newRow("pre-release") << 200 << answer(next.tag() + "-rc.1") << 0 << QString();
        QTest::newRow("server error") << 503 << QByteArray() << 1 << QString();
        QTest::newRow("broken") << 200 << QByteArray("{\"tag_name\": 7}") << 1 << QString();
    }

    void theCommandSaysWhatIsNewer()
    {
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(int, exit);
        QFETCH(QString, latest);
        TestServer server;
        QVERIFY(server.listen());
        server.route(latestPath, Script{status, body});
        QTemporaryDir home;
        QProcess process;
        process.setProcessEnvironment(throwawayHome(home));
        process.start(QStringLiteral(TAVERN_BINARY), {"version", "--check", "--api-url", server.base().toString(), "--json"});
        QVERIFY(process.waitForStarted(10000));
        // The server answers from this thread, so the wait spins its loop.
        QVERIFY(QTest::qWaitFor([&] { return process.state() == QProcess::NotRunning; }, 60000));
        QCOMPARE(process.exitCode(), exit);
        if (exit == 1) {
            const QJsonObject error = QJsonDocument::fromJson(process.readAllStandardError()).object();
            QVERIFY(error.value("error").toString().startsWith("could not check for a newer Tavern"));
            QCOMPARE(error.value("kind").toString(), QStringLiteral("network"));
        } else {
            const QJsonObject result = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
            QCOMPARE(result.value("version").toString(), QString::fromLatin1(tavern::version));
            QCOMPARE(result.value("newer").toBool(), exit == 3);
            QCOMPARE(result.value("latest").toString(), latest);
            if (!latest.isEmpty())
                QCOMPARE(result.value("page").toString(),
                         builtInProject().page.toString() + "/releases/tag/v" + latest);
        }
        // On request only: nothing is remembered, nothing else is written.
        QCOMPARE(QDir(home.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden), QStringList());
    }

    void theCommandInWords()
    {
        TestServer server;
        QVERIFY(server.listen());
        const auto v = *parseVersion(QString::fromLatin1(tavern::version));
        const ReleaseVersion next{v.major, v.minor + 1, 0};
        server.route(latestPath, Script{200, answer(next.tag())});
        QTemporaryDir home;
        QProcess process;
        process.setProcessEnvironment(throwawayHome(home));
        process.start(QStringLiteral(TAVERN_BINARY), {"version", "--check", "--api-url", server.base().toString()});
        QVERIFY(process.waitForStarted(10000));
        QVERIFY(QTest::qWaitFor([&] { return process.state() == QProcess::NotRunning; }, 60000));
        QCOMPARE(process.exitCode(), 3);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()),
                 QStringLiteral("tavern %1\nTavern %2 is out: %3/releases/tag/%4\n")
                     .arg(QString::fromLatin1(tavern::version), next.text(), builtInProject().page.toString(), next.tag()));
        // Plain http to another machine is refused before anything is sent.
        process.start(QStringLiteral(TAVERN_BINARY), {"version", "--check", "--api-url", "http://api.github.com"});
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 1);
    }

    // ---- the check by hand ("Check for Tavern updates", `tavern self-check`)

    void aFailureByHandIsRecordedApart()
    {
        CheckRecord record;
        record.lastAttempt = QDateTime(QDate(2026, 11, 30), QTime(12, 0), QTimeZone::UTC);
        record.latest = ReleaseVersion{0, 2, 0};
        record.lastHandFailure = record.lastAttempt.addSecs(300);
        const QByteArray bytes = serializeCheckRecord(record);
        QVERIFY(bytes.contains("\"lastHandFailure\": \"2026-11-30T12:05:00Z\""));
        QCOMPARE(*parseCheckRecord(bytes), record);
        // A record of an earlier Tavern, without the field, still reads.
        QVERIFY(!parseCheckRecord(R"({"format": 1, "failures": 0})")->lastHandFailure.isValid());
        QVERIFY(!parseCheckRecord(R"({"format": 1, "lastHandFailure": "yesterday"})").ok());
    }

    void theLastAnswerIsGivenAgainForAMinute()
    {
        const ReleaseVersion running{0, 1, 0};
        const QDateTime now(QDate(2026, 11, 30), QTime(12, 0), QTimeZone::UTC);
        CheckRecord record;
        QVERIFY(!recentHandAnswer(record, running, now));
        // A good answer 59 seconds ago is given again; at 60 it is not.
        record.lastAttempt = now.addSecs(-59);
        record.latest = ReleaseVersion{0, 2, 0};
        auto again = recentHandAnswer(record, running, now);
        QVERIFY(again && again->reused);
        QCOMPARE(again->kind, HandAnswer::Kind::Newer);
        QCOMPARE(again->latest, record.latest);
        record.lastAttempt = now.addSecs(-60);
        QVERIFY(!recentHandAnswer(record, running, now));
        // This version: the newest.
        record.lastAttempt = now.addSecs(-10);
        record.latest = running;
        QCOMPARE(recentHandAnswer(record, running, now)->kind, HandAnswer::Kind::Newest);
        // A daily check that failed.
        record.failures = 1;
        QCOMPARE(recentHandAnswer(record, running, now)->kind, HandAnswer::Kind::Failed);
        // A failure by hand after the good answer.
        record.failures = 0;
        record.lastHandFailure = now.addSecs(-5);
        QCOMPARE(recentHandAnswer(record, running, now)->kind, HandAnswer::Kind::Failed);
        // A time after now (the clock was set back) never counts.
        record = CheckRecord{};
        record.lastAttempt = now.addSecs(30);
        QVERIFY(!recentHandAnswer(record, running, now));
    }

    void byHandItAsksAlsoWhenSwitchedOff()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        w.watch->setEnabled(false);
        QSignalSpy hand(w.watch.get(), &ReleaseWatch::handCheckFinished);
        w.watch->start();
        // Also before start() it would ask; the switch is not touched.
        QVERIFY(!w.watch->checkByHand());
        QVERIFY(w.watch->checkingByHand());
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 1; }, 5000));
        const auto found = hand.at(0).at(0).value<HandAnswer>();
        QCOMPARE(found.kind, HandAnswer::Kind::Newer);
        QCOMPARE(found.latest, (std::optional<ReleaseVersion>(ReleaseVersion{0, 2, 0})));
        QVERIFY(!found.reused);
        QCOMPARE(w.watch->offered()->text(), QStringLiteral("0.2.0"));
        QCOMPARE(w.onDisk().lastAttempt, w.now);
        // Still switched off: nothing is asked on the days after.
        w.now = w.now.addDays(3);
        QTest::qWait(150);
        QCOMPARE(w.server.hitCount(latestPath), 1);
    }

    void quickPressesSendOneRequest()
    {
        Watched w;
        Script slow{200, answer(QStringLiteral("v0.2.0"))};
        slow.headerDelayMs = 300;
        w.server.route(latestPath, slow);
        w.watch->setEnabled(false);
        QSignalSpy hand(w.watch.get(), &ReleaseWatch::handCheckFinished);
        w.watch->start();
        // Pressed five times while the answer is on its way.
        for (int press = 0; press < 5; ++press)
            QVERIFY(!w.watch->checkByHand());
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 1; }, 5000));
        QTest::qWait(100);
        QCOMPARE(hand.count(), 1);
        QCOMPARE(w.server.hitCount(latestPath), 1);
        // Pressed again within the minute: the same answer at once.
        const QDateTime answeredAt = w.now;
        for (const int seconds : {0, 30, 59}) {
            w.now = answeredAt.addSecs(seconds);
            const auto again = w.watch->checkByHand();
            QVERIFY(again && again->reused);
            QCOMPARE(again->kind, HandAnswer::Kind::Newer);
        }
        QCOMPARE(w.server.hitCount(latestPath), 1);
        QCOMPARE(w.watch->checksStarted(), 1);
        // A minute after the answer: asked again.
        w.now = answeredAt.addSecs(60);
        QVERIFY(!w.watch->checkByHand());
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 2; }, 5000));
        QCOMPARE(w.server.hitCount(latestPath), 2);
    }

    void aGoodAnswerByHandIsTheDaysCheck()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        // Checked by the schedule two days ago; due now, but the switch is
        // off until after the check by hand.
        CheckRecord earlier;
        earlier.lastAttempt = w.now.addDays(-2);
        QCOMPARE(saveCheckRecord(w.state.filePath("tavern/release-check.json"), earlier), QString());
        w.make();
        w.watch->setEnabled(false);
        QSignalSpy hand(w.watch.get(), &ReleaseWatch::handCheckFinished);
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        QVERIFY(!w.watch->checkByHand());
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 1; }, 5000));
        w.watch->setEnabled(true);
        QCOMPARE(w.watch->nextCheck(), w.now.addDays(1));
        w.now = w.now.addSecs(23 * 3600);
        QTest::qWait(150);
        QCOMPARE(w.server.hitCount(latestPath), 1);
        // The daily check works as before.
        w.now = w.now.addSecs(3600);
        QVERIFY(w.finished(finished, 2));
        QCOMPARE(w.server.hitCount(latestPath), 2);
    }

    void aFailureByHandLeavesTheDailyCheckAlone()
    {
        Watched w;
        w.server.route(latestPath, Script{503, "busy"});
        CheckRecord earlier;
        earlier.lastAttempt = w.now.addSecs(-3600);
        earlier.latest = ReleaseVersion{0, 2, 0};
        QCOMPARE(saveCheckRecord(w.state.filePath("tavern/release-check.json"), earlier), QString());
        w.make();
        QSignalSpy hand(w.watch.get(), &ReleaseWatch::handCheckFinished);
        w.watch->start();
        const QDateTime due = w.watch->nextCheck();
        QVERIFY(!w.watch->checkByHand());
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 1; }, 5000));
        const auto failed = hand.at(0).at(0).value<HandAnswer>();
        QCOMPARE(failed.kind, HandAnswer::Kind::Failed);
        QVERIFY(!failed.detail.isEmpty());
        // The daily schedule, its failures and what is offered stay.
        QCOMPARE(w.onDisk().failures, 0);
        QCOMPARE(w.onDisk().lastAttempt, earlier.lastAttempt);
        QCOMPARE(w.onDisk().lastHandFailure, w.now);
        QCOMPARE(w.watch->nextCheck(), due);
        QCOMPARE(w.watch->offered()->text(), QStringLiteral("0.2.0"));
        // Within the minute: the failure again, nothing asked.
        const int asked = w.server.hitCount(latestPath);
        w.now = w.now.addSecs(20);
        const auto again = w.watch->checkByHand();
        QVERIFY(again && again->reused);
        QCOMPARE(again->kind, HandAnswer::Kind::Failed);
        QCOMPARE(w.server.hitCount(latestPath), asked);
    }

    void byHandNotNowIsForgotten()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"))});
        CheckRecord earlier;
        earlier.lastAttempt = w.now.addSecs(-3600);
        earlier.latest = ReleaseVersion{0, 2, 0};
        earlier.dismissed = ReleaseVersion{0, 2, 0};
        QCOMPARE(saveCheckRecord(w.state.filePath("tavern/release-check.json"), earlier), QString());
        w.make();
        QSignalSpy hand(w.watch.get(), &ReleaseWatch::handCheckFinished);
        w.watch->start();
        QVERIFY(!w.watch->offered());
        QVERIFY(!w.watch->checkByHand());
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 1; }, 5000));
        QCOMPARE(w.watch->offered()->text(), QStringLiteral("0.2.0"));
        QVERIFY(!w.onDisk().dismissed);
    }

    void aPressDuringTheDailyRequestWaitsForIt()
    {
        Watched w;
        Script slow{200, answer(QStringLiteral("v0.2.0"))};
        slow.headerDelayMs = 300;
        w.server.route(latestPath, slow);
        QSignalSpy hand(w.watch.get(), &ReleaseWatch::handCheckFinished);
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        QVERIFY(QTest::qWaitFor([&] { return w.watch->checking(); }, 5000));
        QVERIFY(!w.watch->checkByHand());
        // Switching off now does not drop the request the press waits for.
        w.watch->setEnabled(false);
        QVERIFY(QTest::qWaitFor([&] { return hand.count() == 1; }, 5000));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(w.server.hitCount(latestPath), 1);
        QCOMPARE(hand.at(0).at(0).value<HandAnswer>().kind, HandAnswer::Kind::Newer);
    }

    // `tavern self-check` keeps the same rules, in the same record.
    void theSelfCheckCommandAsksAtMostOnceAMinute()
    {
        TestServer server;
        QVERIFY(server.listen());
        const auto v = *parseVersion(QString::fromLatin1(tavern::version));
        const ReleaseVersion next{v.major, v.minor + 1, 0};
        server.route(latestPath, Script{200, answer(next.tag())});
        QTemporaryDir home;
        const auto run = [&](QStringList arguments) {
            QProcess process;
            process.setProcessEnvironment(throwawayHome(home));
            process.start(QStringLiteral(TAVERN_BINARY), QStringList{"self-check", "--api-url", server.base().toString()} + arguments);
            const bool ended = process.waitForStarted(10000)
                            // The server answers from this thread, so the
                            // wait spins its loop.
                            && QTest::qWaitFor([&] { return process.state() == QProcess::NotRunning; }, 60000);
            return std::tuple{ended ? process.exitCode() : -1, QString::fromUtf8(process.readAllStandardOutput()),
                              QString::fromUtf8(process.readAllStandardError())};
        };
        auto [exit, out, err] = run({"--json"});
        QCOMPARE(exit, 3);
        QJsonObject result = QJsonDocument::fromJson(out.toUtf8()).object();
        QCOMPARE(result.value("version").toString(), QString::fromLatin1(tavern::version));
        QCOMPARE(result.value("newer").toBool(), true);
        QCOMPARE(result.value("latest").toString(), next.text());
        QCOMPARE(result.value("page").toString(), builtInProject().page.toString() + "/releases/tag/" + next.tag());
        QCOMPARE(result.value("asked").toBool(), true);
        QCOMPARE(server.hitCount(latestPath), 1);
        // Remembered where the window keeps it.
        const CheckRecord record = loadCheckRecord(home.filePath("state/tavern/release-check.json"));
        QCOMPARE(record.latest, (std::optional<ReleaseVersion>(next)));
        QVERIFY(record.lastAttempt.isValid());

        // Again at once: the same answer, nothing asked.
        std::tie(exit, out, err) = run({"--json"});
        QCOMPARE(exit, 3);
        result = QJsonDocument::fromJson(out.toUtf8()).object();
        QCOMPARE(result.value("asked").toBool(), false);
        QCOMPARE(result.value("latest").toString(), next.text());
        std::tie(exit, out, err) = run({});
        QCOMPARE(exit, 3);
        QCOMPARE(out, QStringLiteral("Tavern %1 is out: %2/releases/tag/%3\n(the answer of the check less than a minute ago; nothing was asked)\n")
                          .arg(next.text(), builtInProject().page.toString(), next.tag()));
        QCOMPARE(server.hitCount(latestPath), 1);

        // A minute later it asks again; a failure says so, and is given
        // again within the minute without asking.
        CheckRecord older = record;
        older.lastAttempt = record.lastAttempt.addSecs(-61);
        QCOMPARE(saveCheckRecord(home.filePath("state/tavern/release-check.json"), older), QString());
        server.route(latestPath, Script{503, "busy"});
        std::tie(exit, out, err) = run({"--json"});
        QCOMPARE(exit, 1);
        QJsonObject error = QJsonDocument::fromJson(err.toUtf8()).object();
        QVERIFY(error.value("error").toString().startsWith("could not check for a newer Tavern"));
        QVERIFY(error.value("error").toString().endsWith("try again later"));
        QCOMPARE(error.value("kind").toString(), QStringLiteral("network"));
        QCOMPARE(error.value("asked").toBool(), true);
        const int asked = server.hitCount(latestPath);
        QVERIFY(asked >= 2);
        std::tie(exit, out, err) = run({"--json"});
        QCOMPARE(exit, 1);
        error = QJsonDocument::fromJson(err.toUtf8()).object();
        QCOMPARE(error.value("asked").toBool(), false);
        QCOMPARE(server.hitCount(latestPath), asked);
        // The failure left the good answer and the daily schedule alone.
        QCOMPARE(loadCheckRecord(home.filePath("state/tavern/release-check.json")).latest, (std::optional<ReleaseVersion>(next)));
        QCOMPARE(loadCheckRecord(home.filePath("state/tavern/release-check.json")).failures, 0);
    }

    void theSelfCheckCommandSaysTheNewest()
    {
        TestServer server;
        QVERIFY(server.listen());
        server.route(latestPath, Script{200, answer(QStringLiteral("v") + QString::fromLatin1(tavern::version))});
        QTemporaryDir home;
        QProcess process;
        process.setProcessEnvironment(throwawayHome(home));
        process.start(QStringLiteral(TAVERN_BINARY), {"self-check", "--api-url", server.base().toString()});
        QVERIFY(process.waitForStarted(10000));
        QVERIFY(QTest::qWaitFor([&] { return process.state() == QProcess::NotRunning; }, 60000));
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()),
                 QStringLiteral("tavern %1 is the newest version\n").arg(QString::fromLatin1(tavern::version)));
        // Plain http to another machine is refused before anything is sent.
        process.start(QStringLiteral(TAVERN_BINARY), {"self-check", "--api-url", "http://api.github.com", "--json"});
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 1);
        QCOMPARE(QJsonDocument::fromJson(process.readAllStandardError()).object().value("kind").toString(), QStringLiteral("usage"));
        QCOMPARE(server.hitCount(latestPath), 1);
    }

    void aHostilePageFromTheServerIsNotOffered()
    {
        Watched w;
        w.server.route(latestPath, Script{200, answer(QStringLiteral("v0.2.0"), QJsonValue("https://evil.example/download"))});
        QSignalSpy finished(w.watch.get(), &ReleaseWatch::checkFinished);
        w.watch->start();
        QVERIFY(w.finished(finished, 1));
        QCOMPARE(w.watch->offeredPage().toString(), QStringLiteral("https://github.com/VkareGit/tavern/releases/tag/v0.2.0"));
        // The record holds no address at all.
        QFile file(w.state.filePath("tavern/release-check.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!file.readAll().contains("evil"));
    }
};

QTEST_GUILESS_MAIN(ReleaseCheckTests)
#include "tst_releasecheck.moc"
