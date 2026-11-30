// SPDX-License-Identifier: GPL-3.0-or-later
// Fetching a build's objects (src/fetch), against the scripted
// local server of tests/net serving the recorded build
// fixtures/ngdp/37.0.2.256589.255790-eu: the patch tables, both configs,
// the encoding table, the install manifest, the three recorded archive
// indexes, the two recorded archive members at their real offsets and the
// recorded loose object. Nothing here touches the internet.
//
// Blizzard's keys are the referee: the plan over the network must equal the
// plan from the recording, and the three sample files must come out of the
// store with the content keys the install manifest gives. Then the ways a
// mirror goes wrong (a dropped body, wrong bytes at the right length, a
// 404), each shown to keep a bad object out of the store while a retry or
// the next mirror recovers; cancellation; the parallel limit; progress; and
// coalesced ranges.
//
// The loose-object index against synthetic builds
// (tests/install/syntheticbuild.h), whose CDN config names one as
// Blizzard's do: proven, cached and used, so no loose object is asked for
// on a guess and an object on no path is never asked for; each way it can
// be missing or wrong falls back to the guess and never stores a wrong
// object.

#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/resource.h>

#include <zlib.h>

#include "archivelocator.h"
#include "canceltoken.h"
#include "cdnurl.h"
#include "contentfetcher.h"
#include "fetch.h"
#include "fixtures.h"
#include "installplan.h"
#include "networksource.h"
#include "tactconfig.h"
#include "objectstore.h"
#include "syntheticbuild.h"
#include "tactsource.h"
#include "testserver.h"

using namespace tavern;
using tavern::test::Script;
using tavern::test::TestServer;
using tavern::test::fixturePath;
using tavern::test::recordedBuild;
using tavern::test::recordedFile;
using namespace std::chrono_literals;

namespace {

// Binds the result once: QVERIFY2 evaluates its message even on success.
#define VERIFY_OK(expression)                                                                                    \
    do {                                                                                                         \
        const auto &verifyOk = (expression);                                                                     \
        QVERIFY2(verifyOk.ok(), verifyOk.ok() ? "" : qPrintable(verifyOk.error().message));                     \
    } while (false)

const QString cdnPathOfRecording = QStringLiteral("tpr/hs");

net::Settings quick(int parallel = 4)
{
    net::Settings settings;
    settings.parallel = parallel;
    settings.connectTimeout = 3000ms;
    settings.stallTimeout = 3000ms;
    settings.retries = 2;
    settings.retryDelay = 10ms;
    settings.maxRetryDelay = 50ms;
    settings.retryJitter = 0;
    settings.progressInterval = 0ms;
    return settings;
}

QByteArray urlPath(const QString &url)
{
    return QUrl(url).path().toLatin1();
}

QJsonArray recordedFiles()
{
    return QJsonDocument::fromJson(recordedFile(QStringLiteral("index.json"))).object().value(QLatin1String("files")).toArray();
}

// Every recorded response under the path it was recorded from; the archive
// members as slices of their archives at their real offsets.
void serveRecording(TestServer &server)
{
    for (const QJsonValue &value : recordedFiles()) {
        const QJsonObject file = value.toObject();
        const QByteArray body = recordedFile(file.value(QLatin1String("file")).toString());
        QVERIFY(!body.isEmpty());
        const QByteArray path = urlPath(file.value(QLatin1String("url")).toString());
        const QString role = file.value(QLatin1String("role")).toString();
        if (role == QLatin1String("selected archive range")) {
            // "bytes first-last/complete"
            const QString range = file.value(QLatin1String("content_range")).toString();
            const QStringList parts = range.mid(6).split(QRegularExpression(QStringLiteral("[-/]")));
            Script script;
            script.body = body;
            script.bodyOffset = parts.at(0).toLongLong();
            script.completeLength = parts.at(2).toLongLong();
            server.route(path.startsWith("/") ? path : "/" + path, script);
            continue;
        }
        // The recording used us.patch.battle.net:1119/hsb/...; the local
        // server answers the same paths.
        server.route(path, Script{.body = body});
    }
}

NetworkSourceOptions optionsFor(const TestServer &server, int parallel = 4)
{
    NetworkSourceOptions options;
    options.patchService = {server.base()};
    options.region = QStringLiteral("eu");
    options.cdnMirrors = {server.base()};
    options.settings = quick(parallel);
    return options;
}

// Two archived files and three loose ones, of 70 000, 5 000 and 1 bytes.
QList<test::SyntheticFile> looseFiles()
{
    QList<test::SyntheticFile> files;
    files.append(test::SyntheticFile{"Data/archived-1", QByteArray(3000, 'a')});
    files.append(test::SyntheticFile{"Data/archived-2", QByteArray(4000, 'b')});
    test::SyntheticFile large{"Data/loose-large", QByteArray(70000, 'c')};
    large.loose = true;
    test::SyntheticFile small{"Data/loose-small", QByteArray(5000, 'd')};
    small.loose = true;
    test::SyntheticFile tiny{"Data/loose-tiny", QByteArray(1, 'e')};
    tiny.loose = true;
    files += {large, small, tiny};
    return files;
}

QList<ObjectRequest> requestsOf(const InstallPlan &plan)
{
    QList<ObjectRequest> objects;
    for (const PlannedFile &file : plan.files)
        objects.append(ObjectRequest{file.contentKey, file.encodingKey, file.size, file.encodedSize});
    return objects;
}

QList<FetchItem> itemsOf(const QList<ObjectRequest> &objects, const ArchiveLocator &locator)
{
    QList<FetchItem> items;
    for (const ObjectRequest &object : objects)
        items.append(locateItem(object, locator));
    return items;
}

int looseHits(const TestServer &server, const test::SyntheticBuild &build)
{
    int hits = 0;
    for (const test::SyntheticObject &object : build.objects)
        if (object.loose)
            hits += server.hitCount(object.path);
    return hits;
}

QByteArray indexPath(const Md5 &name)
{
    return "/" + cdnPath(QStringLiteral("tpr/hs"), CdnArea::Data, name, u".index")->toLatin1();
}

qsizetype filesUnder(const QString &directory)
{
    qsizetype count = 0;
    QDirIterator it(directory, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++count;
    }
    return count;
}

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
}

// A synthetic object: content cut into chunks of `chunkSize`, alternately
// stored and zlib, framed with a 0x0f table.
struct Synthetic {
    QByteArray content;
    QByteArray encoded;
    ObjectRequest request;
};

Synthetic makeObject(qsizetype size, quint32 seed, qsizetype chunkSize = 16 * 1024)
{
    Synthetic object;
    object.content = randomBytes(size, seed);
    // Make every other chunk compressible.
    for (qsizetype i = chunkSize; i < size; i += 2 * chunkSize)
        for (qsizetype n = i; n < std::min(size, i + chunkSize); ++n)
            object.content[n] = char('a' + n % 7);
    QByteArray table;
    QByteArray body;
    int count = 0;
    for (qsizetype at = 0; at < size || count == 0; at += chunkSize, ++count) {
        const QByteArray part = object.content.mid(at, chunkSize);
        QByteArray chunk;
        if (count % 2 == 1) {
            uLongf bound = compressBound(uLong(part.size()));
            QByteArray z(qsizetype(bound), Qt::Uninitialized);
            compress2(reinterpret_cast<Bytef *>(z.data()), &bound, reinterpret_cast<const Bytef *>(part.data()), uLong(part.size()), 6);
            z.resize(qsizetype(bound));
            chunk = QByteArray(1, 'Z') + z;
        } else {
            chunk = QByteArray(1, 'N') + part;
        }
        appendU32(table, quint32(chunk.size()));
        appendU32(table, quint32(part.size()));
        const Md5 sum = md5Of(chunk);
        table.append(reinterpret_cast<const char *>(sum.data()), 16);
        body += chunk;
        if (at + chunkSize >= size)
            break;
    }
    ++count;
    QByteArray header("BLTE");
    appendU32(header, quint32(12 + table.size()));
    header.append('\x0f');
    header.append(static_cast<char>((count >> 16) & 0xff));
    header.append(static_cast<char>((count >> 8) & 0xff));
    header.append(static_cast<char>(count & 0xff));
    header += table;
    object.encoded = header + body;
    object.request = ObjectRequest{md5Of(object.content), md5Of(header), quint64(size), quint64(object.encoded.size())};
    return object;
}

QByteArray loosePath(const Md5 &encodingKey)
{
    return "/" + cdnPath(cdnPathOfRecording, CdnArea::Data, encodingKey)->toLatin1();
}

QByteArray flipped(QByteArray data, qsizetype at)
{
    if (at < 0 || at >= data.size())
        qFatal("flipped: offset %lld outside %lld bytes", static_cast<long long>(at), static_cast<long long>(data.size()));
    data[at] = static_cast<char>(data.at(at) ^ 0x20);
    return data;
}

FetchOptions fetchOptions(qint64 coalesceGap = -1)
{
    FetchOptions options;
    options.cdnPath = cdnPathOfRecording;
    options.coalesceGap = coalesceGap;
    options.progressIntervalMs = 0;
    return options;
}

// An archive of `count` synthetic objects laid back to back with `gap`
// bytes of filler between them, and the fetch items for them.
struct Archive {
    Md5 name{};
    QByteArray body;
    QList<Synthetic> objects;
    QList<FetchItem> items;
};

Archive makeArchive(int count, qsizetype gap, quint32 seed)
{
    Archive archive;
    archive.name = md5Of(QByteArray("archive ") + QByteArray::number(seed));
    for (int i = 0; i < count; ++i) {
        Synthetic object = makeObject(qsizetype(1000 + (i * 7919) % 40000), seed * 100 + quint32(i));
        const quint64 offset = quint64(archive.body.size());
        archive.body += object.encoded;
        archive.body += QByteArray(gap, '\xee');
        archive.items.append(FetchItem{object.request, ArchiveLocation{archive.name, offset, quint64(object.encoded.size())}});
        archive.objects.append(std::move(object));
    }
    return archive;
}

QByteArray archivePath(const Md5 &name)
{
    return "/" + cdnPath(cdnPathOfRecording, CdnArea::Data, name)->toLatin1();
}

} // namespace

class TestFetch : public QObject {
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void planOverTheNetworkEqualsRecording();
    void storeKeepsTheMetadata();
    void indexesAreFetchedProvenAndCached();
    void corruptIndexNeverEntersTheStore();
    void threeRecordedSamplesEndToEnd();
    void droppedBodyIsRetried();
    void wrongBytesRightLengthNeverStored();
    void wrongBytesOnEveryAttemptFails();
    void notFoundOnOneMirrorUsesTheNext();
    void wrongArchiveMemberIsRefetched();
    void parallelLimitAndProgress();
    void cancelLeavesNothing();
    void storedObjectsAreNotFetched();
    void coalescedRanges();
    void sinkAndDestinationAreExclusive();
    // Limits on what the network may make Tavern hold, and where trust starts.
    void indexesHaveATotalBudget();
    void theIndexBudgetIsChargedWhileTheBytesArrive();
    void theIndexBudgetsHoldBeforeAnythingIsReadOrKept();
    void theVersionTablesComeOverHttps();
    // A broken body resumes into the same sink.
    void brokenLooseObjectResumes_data();
    void brokenLooseObjectResumes();
    void brokenSpanResumesInAMemberAndInAGap_data();
    void brokenSpanResumesInAMemberAndInAGap();
    void brokenIndexResumesWithinItsBudget();

    void looseObjectsComeFromTheirIndex();
    void withoutALooseIndexLooseObjectsAreGuessed();
    void anUnusableLooseIndexFallsBack_data();
    void anUnusableLooseIndexFallsBack();
    void anUnlistedObjectIsAskedForOnAGuess();
    void aWrongLooseSizeNeverStoresAnything();
    void aCancelStopsTheLooseIndex();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<TestServer> m_server;
    std::optional<ObjectStore> m_store;
    QString storeRoot() const { return m_dir->filePath(QStringLiteral("store")); }
};

void TestFetch::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_server = std::make_unique<TestServer>();
    QVERIFY(m_server->listen());
    auto store = ObjectStore::open(storeRoot());
    VERIFY_OK(store);
    m_store.emplace(std::move(*store));
}

void TestFetch::cleanup()
{
    m_store.reset();
    m_server.reset();
    m_dir.reset();
}

void TestFetch::planOverTheNetworkEqualsRecording()
{
    serveRecording(*m_server);
    NetworkSource network(optionsFor(*m_server));
    const auto overNetwork = planInstall(network, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
    VERIFY_OK(overNetwork);
    RecordedSource recorded(fixturePath(QLatin1String(recordedBuild)));
    const auto fromRecording = planInstall(recorded, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
    VERIFY_OK(fromRecording);
    QCOMPARE(overNetwork->files.size(), 5390);
    QCOMPARE(overNetwork->files.size(), fromRecording->files.size());
    for (qsizetype i = 0; i < overNetwork->files.size(); ++i) {
        QCOMPARE(overNetwork->files.at(i).path, fromRecording->files.at(i).path);
        QCOMPARE(overNetwork->files.at(i).contentKey, fromRecording->files.at(i).contentKey);
        QCOMPARE(overNetwork->files.at(i).encodingKey, fromRecording->files.at(i).encodingKey);
    }
    // versions, cdns, two configs, encoding table, install manifest.
    QCOMPARE(network.networkRequests(), 6);
    QCOMPARE(m_server->hitCount("/hsb/cdns"), 1);
}

void TestFetch::storeKeepsTheMetadata()
{
    serveRecording(*m_server);
    {
        NetworkSource network(optionsFor(*m_server), &*m_store);
        VERIFY_OK(planInstall(network, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")}));
        QCOMPARE(network.storeHits(), 0);
    }
    const auto usage = m_store->usage();
    QCOMPARE(usage->config.objects, 2);
    QCOMPARE(usage->encoded.objects, 2);
    NetworkSource again(optionsFor(*m_server), &*m_store);
    VERIFY_OK(planInstall(again, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")}));
    // Only the two patch tables, which say what is current, go out again.
    QCOMPARE(again.networkRequests(), 2);
    QCOMPARE(again.storeHits(), 4);
}

void TestFetch::indexesAreFetchedProvenAndCached()
{
    serveRecording(*m_server);
    const QList<Md5> archives = {*md5FromHex(u"01a1eb34da1545335a6de51713f60a47"), *md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd"),
                                 *md5FromHex(u"839fbe893e28e1e82cd1b8f22b45821c")};
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto locator = network.locateArchives(archives);
    VERIFY_OK(locator);
    QCOMPARE(locator->archiveCount(), 3);
    // 1 056 entries in the first index (tools/verify_fixture_formats.py); the other two are recorded
    // for the two sample files.
    QVERIFY(locator->entryCount() > 1056);
    const auto first = locator->find(*md5FromHex(u"0034e0ff2f918568f7ca8fe32732939d"));
    QVERIFY(first);
    QCOMPARE(first->offset, quint64(165445187));
    QCOMPARE(first->size, quint64(55204));
    const auto pkgInfo = locator->find(*md5FromHex(u"eed2d3c5f9831e604fa1a8d8b9526bcd"));
    QVERIFY(pkgInfo);
    QCOMPARE(pkgInfo->archive, archives.at(2));
    QCOMPARE(pkgInfo->offset, quint64(268435388));
    QCOMPARE(pkgInfo->size, quint64(51));
    QVERIFY(!locator->find(*md5FromHex(u"40563c9104d6e73f4fb15e288213aba7")));
    QCOMPARE(m_store->usage()->index.objects, 3);

    NetworkSource again(optionsFor(*m_server), &*m_store);
    VERIFY_OK(again.locateArchives(archives));
    QCOMPARE(again.storeHits(), 3);
    QCOMPARE(m_server->hitCount(urlPath(QStringLiteral("/tpr/hs/data/01/a1/01a1eb34da1545335a6de51713f60a47.index"))), 1);
}

void TestFetch::corruptIndexNeverEntersTheStore()
{
    serveRecording(*m_server);
    const Md5 archive = *md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd");
    const QByteArray good = recordedFile(QStringLiteral("76ac32f6a96482834d4b2e5e55a117cd.index"));
    const QByteArray path = "/tpr/hs/data/76/ac/76ac32f6a96482834d4b2e5e55a117cd.index";
    // An entry changed: same length, so only the proof can tell.
    m_server->route(path, Script{.body = flipped(good, 100)});
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto failed = network.locateArchives({archive});
    QVERIFY(!failed);
    QVERIFY2(failed.error().message.contains(QLatin1String("mismatch")), qPrintable(failed.error().message));
    // 1 try + 2 retries, every one refused.
    QCOMPARE(m_server->hitCount(path), 3);
    QVERIFY(!m_store->contains(StoreArea::Index, archive));
    // The second answer is right: the retry recovers.
    m_server->route(path, QList<Script>{Script{.body = flipped(good, 100)}, Script{.body = good}});
    NetworkSource again(optionsFor(*m_server), &*m_store);
    VERIFY_OK(again.locateArchives({archive}));
    QVERIFY(m_store->contains(StoreArea::Index, archive));
}

// The three files whose objects bin/record-fixtures kept: a PkgInfo of the
// browser (zlib, inside archive 839f...), a texture bundle (stored, inside
// archive 76ac...) and a sound bundle (a 2 MB loose object). Each is found
// through the plan and the indexes, fetched, decoded into the store and
// compared with the content key Blizzard's manifest gives.
void TestFetch::threeRecordedSamplesEndToEnd()
{
    serveRecording(*m_server);
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto plan = planInstall(network, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
    VERIFY_OK(plan);
    const auto locator = network.locateArchives({*md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd"), *md5FromHex(u"839fbe893e28e1e82cd1b8f22b45821c")});
    VERIFY_OK(locator);

    QSet<QString> samplePaths;
    for (const QJsonValue &value : recordedFiles())
        if (value.toObject().contains(QLatin1String("for_path")))
            samplePaths.insert(value.toObject().value(QLatin1String("for_path")).toString());
    QCOMPARE(samplePaths.size(), 3);
    QList<FetchItem> items;
    int inArchives = 0;
    for (const PlannedFile &file : plan->files) {
        if (!samplePaths.contains(file.source))
            continue;
        items.append(locateItem(ObjectRequest{file.contentKey, file.encodingKey, file.size, file.encodedSize}, *locator));
        inArchives += items.last().archive ? 1 : 0;
    }
    QCOMPARE(items.size(), 3);
    QCOMPARE(inArchives, 2);

    QList<FetchProgress> seen;
    const FetchReport report = fetchContent(**network.cdnDownloader(), *m_store, items, fetchOptions(),
                                            [&](const FetchProgress &progress, ContentFetcher &) { seen.append(progress); });
    QVERIFY2(report.ok(), qPrintable(report.failures.isEmpty() ? QString() : report.failures.front().message));
    QCOMPARE(report.progress.filesTotal, 3);
    QCOMPARE(report.progress.filesDone, 3);
    QCOMPARE(report.progress.bytesTotal, qint64(8 + 2119 + 2103684));
    QCOMPARE(report.progress.bytesDone, report.progress.bytesTotal);
    QCOMPARE(report.progress.bytesReceived, qint64(51 + 2156 + 2104521));
    QVERIFY(!seen.isEmpty());
    QCOMPARE(seen.last().filesDone, 3);
    for (const FetchItem &item : items) {
        const auto stored = m_store->read(StoreArea::Content, item.object.contentKey);
        VERIFY_OK(stored);
        QCOMPARE(md5Of(*stored), item.object.contentKey);
        QCOMPARE(quint64(stored->size()), item.object.contentSize);
    }
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
}

void TestFetch::droppedBodyIsRetried()
{
    const Synthetic object = makeObject(300000, 1);
    Script dropped{.body = object.encoded, .sendBytes = 1000};
    m_server->route(loosePath(object.request.encodingKey), QList<Script>{dropped, Script{.body = object.encoded}});
    net::Downloader downloader({m_server->base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, {FetchItem{object.request, {}}}, fetchOptions());
    QVERIFY(report.ok());
    // At least the dropped attempt and one more. On a loaded machine the
    // short test timeouts can cut a healthy attempt too, which costs another
    // try and is the same behaviour, so the count is a lower bound.
    QVERIFY(m_server->hitCount(loosePath(object.request.encodingKey)) >= 2);
    QCOMPARE(*m_store->read(StoreArea::Content, object.request.contentKey), object.content);
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
}

// Mirror A serves the object with one byte changed (the right length, so the
// download layer cannot tell); mirror B serves it right. The bad body fails
// its proof while it streams, A is demoted, B is tried and the object is
// stored once, correct.
void TestFetch::wrongBytesRightLengthNeverStored()
{
    TestServer good;
    QVERIFY(good.listen());
    // In the chunk table, in the middle of the chunks, the last byte.
    for (const double where : {-1.0, 0.5, 1.0}) {
        const Synthetic object = makeObject(300000, quint32(where * 10 + 20));
        const qsizetype at = where < 0 ? 20 : std::min(object.encoded.size() - 1, qsizetype(where * double(object.encoded.size())));
        const QByteArray path = loosePath(object.request.encodingKey);
        m_server->route(path, Script{.body = flipped(object.encoded, at)});
        good.route(path, Script{.body = object.encoded});
        net::Downloader downloader({m_server->base(), good.base()}, quick());
        const FetchReport report = fetchContent(downloader, *m_store, {FetchItem{object.request, {}}}, fetchOptions());
        QVERIFY2(report.ok(), qPrintable(report.failures.isEmpty() ? QString() : report.failures.front().message));
        QCOMPARE(m_server->hitCount(path), 1);
        QCOMPARE(good.hitCount(path), 1);
        QCOMPARE(*m_store->read(StoreArea::Content, object.request.contentKey), object.content);
        QCOMPARE(downloader.mirrorOrder().front(), good.base());
    }
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
}

void TestFetch::wrongBytesOnEveryAttemptFails()
{
    const Synthetic object = makeObject(100000, 7);
    const QByteArray path = loosePath(object.request.encodingKey);
    m_server->route(path, Script{.body = flipped(object.encoded, object.encoded.size() - 1)});
    net::Downloader downloader({m_server->base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, {FetchItem{object.request, {}}}, fetchOptions());
    QVERIFY(!report.ok());
    QCOMPARE(report.failures.size(), 1);
    QCOMPARE(report.failures.front().kind, net::NetError::Mismatch);
    QVERIFY2(report.failures.front().message.contains(QLatin1String("checksum")), qPrintable(report.failures.front().message));
    QCOMPARE(report.progress.filesFailed, 1);
    QCOMPARE(m_server->hitCount(path), 3);
    QVERIFY(!m_store->contains(StoreArea::Content, object.request.contentKey));
    QCOMPARE(m_store->usage()->content.objects, 0);
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
}

void TestFetch::notFoundOnOneMirrorUsesTheNext()
{
    TestServer second;
    QVERIFY(second.listen());
    const Synthetic object = makeObject(50000, 8);
    const QByteArray path = loosePath(object.request.encodingKey);
    second.route(path, Script{.body = object.encoded});
    // The first server has no route: 404.
    net::Downloader downloader({m_server->base(), second.base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, {FetchItem{object.request, {}}}, fetchOptions());
    QVERIFY(report.ok());
    QCOMPARE(m_server->hitCount(path), 1);
    QCOMPARE(second.hitCount(path), 1);
    QVERIFY(m_store->contains(StoreArea::Content, object.request.contentKey));
}

void TestFetch::wrongArchiveMemberIsRefetched()
{
    Archive archive = makeArchive(5, 100, 3);
    const FetchItem &victim = archive.items.at(2);
    // The server routes by path, not by range: the first five answers come
    // from a copy of the archive with one byte of the victim changed, so the
    // victim's first range fails its proof and only its retry (the sixth
    // answer, from the right copy) stores it. The other four members are
    // not touched by the change and are stored at the first try.
    Script bad{.body = flipped(archive.body, qsizetype(victim.archive->offset + victim.archive->size - 1))};
    m_server->route(archivePath(archive.name), QList<Script>{bad, bad, bad, bad, bad, Script{.body = archive.body}});
    net::Downloader downloader({m_server->base()}, quick(1));
    const FetchReport report = fetchContent(downloader, *m_store, archive.items, fetchOptions());
    QVERIFY(report.ok());
    QCOMPARE(report.requests, 5);
    QCOMPARE(m_server->hitCount(archivePath(archive.name)), 6);
    for (const Synthetic &object : std::as_const(archive.objects))
        QCOMPARE(*m_store->read(StoreArea::Content, object.request.contentKey), object.content);
}

void TestFetch::parallelLimitAndProgress()
{
    QList<FetchItem> items;
    qint64 total = 0;
    for (quint32 i = 0; i < 40; ++i) {
        const Synthetic object = makeObject(qsizetype(20000 + i * 1000), 100 + i);
        m_server->route(loosePath(object.request.encodingKey), Script{.body = object.encoded, .headerDelayMs = 20});
        items.append(FetchItem{object.request, {}});
        total += qint64(object.request.contentSize);
    }
    net::Downloader downloader({m_server->base()}, quick(3));
    QList<FetchProgress> seen;
    const FetchReport report = fetchContent(downloader, *m_store, items, fetchOptions(),
                                            [&](const FetchProgress &progress, ContentFetcher &) { seen.append(progress); });
    QVERIFY(report.ok());
    QCOMPARE(m_server->maxConcurrent(), 3);
    QCOMPARE(report.progress.filesDone, 40);
    QCOMPARE(report.progress.bytesDone, total);
    QCOMPARE(report.progress.bytesTotal, total);
    for (qsizetype i = 1; i < seen.size(); ++i) {
        QVERIFY(seen.at(i).filesDone >= seen.at(i - 1).filesDone);
        QVERIFY(seen.at(i).bytesDone >= seen.at(i - 1).bytesDone);
        QVERIFY(seen.at(i).bytesReceived >= seen.at(i - 1).bytesReceived);
    }
    QCOMPARE(seen.last().filesDone, 40);
}

void TestFetch::cancelLeavesNothing()
{
    QList<FetchItem> items;
    for (quint32 i = 0; i < 6; ++i) {
        const Synthetic object = makeObject(200000, 200 + i);
        // 2 KB every 10 ms: far from done when the cancel comes.
        m_server->route(loosePath(object.request.encodingKey),
                        Script{.body = object.encoded, .trickleIntervalMs = 10, .trickleBytes = 2048});
        items.append(FetchItem{object.request, {}});
    }
    net::Downloader downloader({m_server->base()}, quick(3));
    QElapsedTimer clock;
    clock.start();
    const FetchReport report = fetchContent(downloader, *m_store, items, fetchOptions(),
                                            [&](const FetchProgress &progress, ContentFetcher &fetcher) {
                                                if (progress.bytesReceived > 20000)
                                                    fetcher.cancel();
                                            });
    QVERIFY(report.cancelled);
    QVERIFY(!report.ok());
    QCOMPARE(report.failures.size(), 0);
    QCOMPARE(report.progress.filesDone, 0);
    QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
    QCOMPARE(m_store->usage()->content.objects, 0);
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
    QCOMPARE(downloader.unfinished(), 0);
}

void TestFetch::storedObjectsAreNotFetched()
{
    const Synthetic object = makeObject(10000, 9);
    m_server->route(loosePath(object.request.encodingKey), Script{.body = object.encoded});
    net::Downloader downloader({m_server->base()}, quick());
    // The same content twice (two paths, one object) and once more later.
    QVERIFY(fetchContent(downloader, *m_store, {FetchItem{object.request, {}}, FetchItem{object.request, {}}}, fetchOptions()).ok());
    QCOMPARE(m_server->hitCount(loosePath(object.request.encodingKey)), 1);
    const FetchReport again = fetchContent(downloader, *m_store, {FetchItem{object.request, {}}}, fetchOptions());
    QVERIFY(again.ok());
    QCOMPARE(again.requests, 0);
    QCOMPARE(again.progress.filesAlreadyStored, 1);
    QCOMPARE(m_server->hitCount(loosePath(object.request.encodingKey)), 1);
}

// 30 objects of one archive with 200 bytes between them: fetched one by
// one, then as spans of at most 256 KB with a gap allowance of 1 KB, where
// the first answer has one member changed. Every object is stored right
// either way; the spans need a handful of requests instead of 30.
void TestFetch::coalescedRanges()
{
    Archive archive = makeArchive(30, 200, 4);
    FetchOptions options = fetchOptions(1024);
    options.maxSpanBytes = 256 * 1024;
    // The spans the fetcher will form (members are 200 bytes apart, so only
    // the size limit cuts): counted here so the script below can be exact.
    int spans = 0;
    quint64 spanStart = 0;
    for (qsizetype i = 0; i < archive.items.size(); ++i) {
        const ArchiveLocation &at = *archive.items.at(i).archive;
        if (i == 0 || at.offset + at.size - spanStart > quint64(options.maxSpanBytes)) {
            ++spans;
            spanStart = at.offset;
        }
    }
    // The last member is the victim, so it is in the last span; with one
    // connection the spans go out in offset order. Every answer up to and
    // including the last span's first has the victim's byte changed; only
    // that span fails its proof, and its retry gets the right archive.
    const FetchItem &victim = archive.items.last();
    const Script bad{.body = flipped(archive.body, qsizetype(victim.archive->offset + 40))};
    QList<Script> answers(spans, bad);
    answers.append(Script{.body = archive.body});
    m_server->route(archivePath(archive.name), answers);
    net::Downloader downloader({m_server->base()}, quick(1));
    const FetchReport report = fetchContent(downloader, *m_store, archive.items, options);
    QVERIFY2(report.ok(), qPrintable(report.failures.isEmpty() ? QString() : report.failures.front().message));
    QCOMPARE(report.requests, qint64(spans));
    QVERIFY2(spans < 10, qPrintable(QString::number(spans)));
    QCOMPARE(m_server->hitCount(archivePath(archive.name)), spans + 1);
    for (const Synthetic &object : std::as_const(archive.objects))
        QCOMPARE(*m_store->read(StoreArea::Content, object.request.contentKey), object.content);
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
    qInfo("30 members in %d coalesced requests", spans);
}

void TestFetch::sinkAndDestinationAreExclusive()
{
    net::Downloader downloader({m_server->base()}, quick());
    net::Request request;
    request.path = QStringLiteral("x");
    request.destination = m_dir->filePath(QStringLiteral("file"));
    request.sink = std::make_shared<ProvingMemorySink>(100, [](QByteArrayView) { return Status{}; });
    const net::Outcome outcome = net::fetch(downloader, request);
    QCOMPARE(outcome.error, net::NetError::InvalidRequest);
}

void TestFetch::indexesHaveATotalBudget()
{
    serveRecording(*m_server);
    const QList<Md5> archives = {*md5FromHex(u"01a1eb34da1545335a6de51713f60a47"), *md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd"),
                                 *md5FromHex(u"839fbe893e28e1e82cd1b8f22b45821c")};
    // Together the three recorded indexes hold more than these budgets.
    NetworkSourceOptions bytes = optionsFor(*m_server);
    bytes.maxIndexBytesTotal = 40000;
    bytes.indexBatch = 1;
    const auto tooLarge = NetworkSource(bytes).locateArchives(archives);
    QVERIFY(!tooLarge);
    QCOMPARE(tooLarge.error().kind, ErrorKind::TooLarge);
    NetworkSourceOptions entries = optionsFor(*m_server);
    entries.maxIndexEntriesTotal = 1500;
    const auto tooMany = NetworkSource(entries).locateArchives(archives);
    QVERIFY(!tooMany);
    QCOMPARE(tooMany.error().kind, ErrorKind::TooLarge);
    // The batches give the same lookup as one pass.
    NetworkSourceOptions small = optionsFor(*m_server);
    small.indexBatch = 1;
    const auto batched = NetworkSource(small).locateArchives(archives);
    VERIFY_OK(batched);
    const auto whole = NetworkSource(optionsFor(*m_server)).locateArchives(archives);
    VERIFY_OK(whole);
    QCOMPARE(batched->entryCount(), whole->entryCount());
    QCOMPARE(batched->find(*md5FromHex(u"eed2d3c5f9831e604fa1a8d8b9526bcd"))->offset, quint64(268435388));
    // An archive listed twice is refused before anything is fetched.
    const int before = m_server->hitCount(urlPath(QStringLiteral("/tpr/hs/data/01/a1/01a1eb34da1545335a6de51713f60a47.index")));
    NetworkSource twice(optionsFor(*m_server));
    const auto doubled = twice.locateArchives({archives.at(0), archives.at(1), archives.at(0)});
    QVERIFY(!doubled);
    QCOMPARE(doubled.error().kind, ErrorKind::Ambiguous);
    QCOMPARE(m_server->hitCount(urlPath(QStringLiteral("/tpr/hs/data/01/a1/01a1eb34da1545335a6de51713f60a47.index"))), before);
    // And a CDN config that lists one twice does not parse.
    const QByteArray config = "# CDN Configuration\n\narchives = 01a1eb34da1545335a6de51713f60a47 76ac32f6a96482834d4b2e5e55a117cd "
                              "01a1eb34da1545335a6de51713f60a47\n";
    const auto parsed = parseCdnConfig(config);
    QVERIFY(!parsed);
    QCOMPARE(parsed.error().kind, ErrorKind::Ambiguous);
}

void TestFetch::theIndexBudgetIsChargedWhileTheBytesArrive()
{
    // The total budget of the archive indexes is charged
    // as bytes arrive, across every index of a batch in flight, and a batch
    // that goes over it writes nothing to the store. One index of the batch
    // is answered with 4 MiB (more than the whole budget): the download is
    // stopped at the budget (TooLarge), not received whole and then
    // refused by its proof, and the two good indexes fetched with it are not
    // stored either.
    serveRecording(*m_server);
    const QList<Md5> archives = {*md5FromHex(u"01a1eb34da1545335a6de51713f60a47"), *md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd"),
                                 *md5FromHex(u"839fbe893e28e1e82cd1b8f22b45821c")};
    m_server->route("/tpr/hs/data/83/9f/839fbe893e28e1e82cd1b8f22b45821c.index", Script{.body = QByteArray(4 << 20, 'x')});
    NetworkSourceOptions options = optionsFor(*m_server);
    options.maxIndexBytesTotal = 28868 + 45348 + 1000;
    NetworkSource network(options, &*m_store);
    const auto refused = network.locateArchives(archives);
    QVERIFY(!refused);
    QVERIFY2(refused.error().kind == ErrorKind::TooLarge, qPrintable(refused.error().message));
    QCOMPARE(m_store->usage()->index.objects, 0);
    // An index the store holds counts too, before anything is fetched.
    serveRecording(*m_server);
    {
        NetworkSource first(optionsFor(*m_server), &*m_store);
        VERIFY_OK(first.locateArchives({archives.at(1)}));
    }
    options.maxIndexBytesTotal = 45348 - 1;
    const int before = m_server->hitCount(urlPath(QStringLiteral("/tpr/hs/data/01/a1/01a1eb34da1545335a6de51713f60a47.index")));
    const auto overStored = NetworkSource(options, &*m_store).locateArchives({archives.at(1), archives.at(0)});
    QVERIFY(!overStored);
    QCOMPARE(overStored.error().kind, ErrorKind::TooLarge);
    QCOMPARE(m_server->hitCount(urlPath(QStringLiteral("/tpr/hs/data/01/a1/01a1eb34da1545335a6de51713f60a47.index"))), before);
}

void TestFetch::theVersionTablesComeOverHttps()
{
    // Draft 38: by default the two tables that name the build come from
    // Blizzard's version service over https, and no http host is in the
    // list to fall back to; a plain-http service is only ever one a caller
    // names, and it is reported as not authenticated.
    const NetworkSourceOptions defaults;
    QVERIFY(!defaults.patchService.isEmpty());
    for (const QUrl &url : defaults.patchService) {
        QCOMPARE(url.scheme(), QStringLiteral("https"));
        QVERIFY2(url.host().endsWith(QLatin1String(".version.battle.net")), qPrintable(url.toString()));
    }
    QVERIFY(patchServiceAuthenticated(defaults.patchService));
    QVERIFY(NetworkSource(defaults).patchAuthenticated());
    QVERIFY(!patchServiceAuthenticated({QUrl(QStringLiteral("http://us.patch.battle.net:1119"))}));
    QVERIFY(!patchServiceAuthenticated(defaults.patchService + QList<QUrl>{QUrl(QStringLiteral("http://us.patch.battle.net:1119"))}));
    QVERIFY(!NetworkSource(optionsFor(*m_server)).patchAuthenticated());
    // The tables' paths on that service are the ones the recording has:
    // {base}/{product}/{versions,cdns}, base .../v2/products.
    QCOMPARE(defaults.patchService.front().path(), QStringLiteral("/v2/products"));
}

void TestFetch::theIndexBudgetsHoldBeforeAnythingIsReadOrKept()
{
    // The entry budget: a batch whose indexes list more
    // entries than are left is refused before any of it is parsed or put
    // into the store. The byte budget: an index in the store larger than
    // what is left is refused before it is read into memory (a 512 MiB one
    // here; the process's peak memory shows whether it was read).
    serveRecording(*m_server);
    const QList<Md5> archives = {*md5FromHex(u"01a1eb34da1545335a6de51713f60a47"), *md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd"),
                                 *md5FromHex(u"839fbe893e28e1e82cd1b8f22b45821c")};
    NetworkSourceOptions entries = optionsFor(*m_server);
    entries.maxIndexEntriesTotal = 10;
    const auto tooMany = NetworkSource(entries, &*m_store).locateArchives(archives);
    QVERIFY(!tooMany);
    QCOMPARE(tooMany.error().kind, ErrorKind::TooLarge);
    QCOMPARE(m_store->usage()->index.objects, 0);

    const QString stored = m_store->pathOf(StoreArea::Index, archives.at(0));
    QVERIFY(QDir().mkpath(QFileInfo(stored).absolutePath()));
    {
        QFile file(stored);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(qint64(512) << 20));
    }
    QVERIFY(m_store->contains(StoreArea::Index, archives.at(0)));
    NetworkSourceOptions bytes = optionsFor(*m_server);
    bytes.maxIndexBytesTotal = 40000;
    bytes.maxObjectBytes = qint64(1) << 30;
    struct rusage before{};
    ::getrusage(RUSAGE_SELF, &before);
    const auto overBudget = NetworkSource(bytes, &*m_store).locateArchives({archives.at(0)});
    struct rusage after{};
    ::getrusage(RUSAGE_SELF, &after);
    QVERIFY(!overBudget);
    QCOMPARE(overBudget.error().kind, ErrorKind::TooLarge);
    const long grownKiB = after.ru_maxrss - before.ru_maxrss;
    QVERIFY2(grownKiB < 128 * 1024, qPrintable(QStringLiteral("the stored index was read: the peak grew by %1 KiB").arg(grownKiB)));
    QVERIFY(QFile::remove(stored));
}

namespace {

QList<test::Hit> rangedHits(const TestServer &server, const QByteArray &path)
{
    QList<test::Hit> found;
    for (const test::Hit &hit : server.hits(path))
        if (!hit.range.isEmpty())
            found.append(hit);
    return found;
}

} // namespace

void TestFetch::brokenLooseObjectResumes_data()
{
    QTest::addColumn<qint64>("breakAt");
    QTest::newRow("in the BLTE header") << qint64(30);
    QTest::newRow("inside a stored chunk") << qint64(5000);
    QTest::newRow("inside a zlib chunk") << qint64(20000);
    QTest::newRow("one byte short") << qint64(-1);
}

void TestFetch::brokenLooseObjectResumes()
{
    // The decoder and the store's writer are kept across the break and the
    // next bytes continue them; the content key the store proves is the
    // same as for a download in one piece.
    QFETCH(qint64, breakAt);
    const Synthetic object = makeObject(100000, 60);
    if (breakAt < 0)
        breakAt = object.encoded.size() - 1;
    const QByteArray path = loosePath(object.request.encodingKey);
    const Script whole{.body = object.encoded, .etag = "\"loose\""};
    Script broken = whole;
    broken.sendBytes = breakAt;
    m_server->route(path, QByteArray(), QList<Script>{broken, whole});
    m_server->route(path, whole);
    net::Settings settings = quick();
    settings.resumeMinBytes = 1;
    net::Downloader downloader({m_server->base()}, settings);
    const FetchReport report = fetchContent(downloader, *m_store, {FetchItem{object.request, {}}}, fetchOptions());
    QVERIFY2(report.ok(), qPrintable(report.failures.isEmpty() ? QString() : report.failures.front().message));
    QCOMPARE(*m_store->read(StoreArea::Content, object.request.contentKey), object.content);
    const QList<test::Hit> resumed = rangedHits(*m_server, path);
    QCOMPARE(resumed.size(), 1);
    QCOMPARE(resumed[0].range, "bytes=" + QByteArray::number(breakAt) + '-' + QByteArray::number(object.encoded.size() - 1));
    // Every byte received once: the break and the rest.
    QCOMPARE(report.progress.bytesReceived, qint64(object.encoded.size()));
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
}

void TestFetch::brokenSpanResumesInAMemberAndInAGap_data()
{
    QTest::addColumn<int>("member");
    QTest::addColumn<qint64>("into");
    // Bytes into the member (its size or more: into the gap after it).
    QTest::newRow("inside the first member") << 0 << qint64(100);
    QTest::newRow("inside a middle member") << 4 << qint64(777);
    QTest::newRow("at a member's end") << 5 << qint64(0);
    QTest::newRow("inside a gap") << 6 << qint64(-150);
    QTest::newRow("inside the last member") << 11 << qint64(1);
}

void TestFetch::brokenSpanResumesInAMemberAndInAGap()
{
    // Twelve members 200 bytes apart, fetched as one coalesced range that
    // starts inside the archive; the range breaks inside a member, at a
    // member's end or in a gap. The rest is asked for from the archive
    // offset of the next byte, members stored before the break are not
    // written again, and every object comes out with its content key.
    QFETCH(int, member);
    QFETCH(qint64, into);
    Archive archive = makeArchive(12, 200, 61);
    // Something before the first member, so the span is a range of a range.
    const QByteArray lead(5000, '\x11');
    archive.body.prepend(lead);
    for (FetchItem &item : archive.items)
        item.archive->offset += quint64(lead.size());
    const ArchiveLocation &at = *archive.items.at(member).archive;
    const qint64 spanStart = qint64(archive.items.front().archive->offset);
    const qint64 spanEnd = qint64(archive.items.back().archive->offset + archive.items.back().archive->size);
    const qint64 breakAt = into >= 0 ? qint64(at.offset) - spanStart + into : qint64(at.offset - quint64(spanStart) + at.size) - into;
    const QByteArray first = "bytes=" + QByteArray::number(spanStart) + '-' + QByteArray::number(spanEnd - 1);
    const QByteArray path = archivePath(archive.name);
    const Script whole{.body = archive.body, .etag = "\"archive\""};
    Script broken = whole;
    broken.sendBytes = breakAt;
    m_server->route(path, first, QList<Script>{broken, whole});
    m_server->route(path, whole);
    net::Settings settings = quick(1);
    settings.resumeMinBytes = 1;
    net::Downloader downloader({m_server->base()}, settings);
    FetchOptions options = fetchOptions(1024);
    options.maxSpanBytes = 1 << 20;
    const FetchReport report = fetchContent(downloader, *m_store, archive.items, options);
    QVERIFY2(report.ok(), qPrintable(report.failures.isEmpty() ? QString() : report.failures.front().message));
    QCOMPARE(report.requests, qint64(1));
    for (const Synthetic &object : std::as_const(archive.objects))
        QCOMPARE(md5Of(*m_store->read(StoreArea::Content, object.request.contentKey)), object.request.contentKey);
    const QList<test::Hit> hits = m_server->hits(path);
    QCOMPARE(hits.front().range, first);
    QCOMPARE(hits.back().range, "bytes=" + QByteArray::number(spanStart + breakAt) + '-' + QByteArray::number(spanEnd - 1));
    QCOMPARE(hits.back().ifRange, QByteArray("\"archive\""));
    QCOMPARE(report.progress.filesDone, qint64(12));
    QCOMPARE(filesUnder(storeRoot() + QStringLiteral("/tmp")), 0);
}

void TestFetch::brokenIndexResumesWithinItsBudget()
{
    // The budgeted index sink keeps what it was charged across the break,
    // and charges only the rest: a budget of exactly the index's size
    // holds, which a second charge for the resumed bytes would not.
    serveRecording(*m_server);
    const Md5 archive = *md5FromHex(u"76ac32f6a96482834d4b2e5e55a117cd");
    const QByteArray path = "/tpr/hs/data/76/ac/76ac32f6a96482834d4b2e5e55a117cd.index";
    const QByteArray index = recordedFile(QStringLiteral("76ac32f6a96482834d4b2e5e55a117cd.index"));
    QCOMPARE(index.size(), qsizetype(45348));
    const Script whole{.body = index, .lastModified = "Thu, 21 May 2026 15:25:54 GMT", .date = "Mon, 30 Nov 2026 07:29:20 GMT"};
    Script broken = whole;
    broken.sendBytes = 20000;
    m_server->route(path, QByteArray(), QList<Script>{broken, whole});
    m_server->route(path, whole);
    NetworkSourceOptions options = optionsFor(*m_server);
    options.settings.resumeMinBytes = 1;
    options.maxIndexBytesTotal = index.size();
    NetworkSource network(options, &*m_store);
    const auto located = network.locateArchives({archive});
    VERIFY_OK(located);
    QVERIFY(located->entryCount() > 0);
    const QList<test::Hit> resumed = rangedHits(*m_server, path);
    QCOMPARE(resumed.size(), 1);
    QCOMPARE(resumed[0].range, QByteArray("bytes=20000-45347"));
    QCOMPARE(resumed[0].ifRange, QByteArray("Thu, 21 May 2026 15:25:54 GMT"));
    QCOMPARE(*m_store->read(StoreArea::Index, archive), index);
}

void TestFetch::looseObjectsComeFromTheirIndex()
{
    const test::SyntheticBuild build = test::makeBuild(looseFiles(), QStringLiteral("1.0.0.1"), 1);
    QVERIFY(build.fileIndex.has_value());
    test::serveBuild(*m_server, build);
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto plan = planInstall(network, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
    VERIFY_OK(plan);
    QCOMPARE(plan->cdnConfig.fileIndex, build.fileIndex);
    // The CDN config this source returned names the loose-object index.
    const auto locator = network.locateArchives(plan->cdnConfig.archives);
    VERIFY_OK(locator);
    QVERIFY(locator->knowsLooseObjects());
    QVERIFY2(locator->looseNote().isEmpty(), qPrintable(locator->looseNote()));
    QCOMPARE(locator->looseCount(), 3);
    for (const test::SyntheticObject &object : build.objects) {
        QCOMPARE(locator->looseSize(object.encodingKey).has_value(), object.loose);
        if (object.loose)
            QCOMPARE(*locator->looseSize(object.encodingKey), object.encodedSize);
    }
    // Proven into the store with the archive indexes.
    QCOMPARE(m_store->usage()->index.objects, plan->cdnConfig.archives.size() + 1);
    QCOMPARE(m_server->hitCount(indexPath(*build.fileIndex)), 1);

    const QList<FetchItem> items = itemsOf(requestsOf(*plan), *locator);
    net::Downloader downloader({m_server->base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, items, fetchOptions());
    QVERIFY(report.ok());
    QCOMPARE(report.looseListed, 3);
    QCOMPARE(report.looseGuessed, 0);
    QCOMPARE(report.unlisted, 0);
    QCOMPARE(looseHits(*m_server, build), 3);
    for (const test::SyntheticObject &object : build.objects)
        QVERIFY(m_store->contains(StoreArea::Content, object.contentKey));

    // Next time from the store, proven again by its parse.
    NetworkSource again(optionsFor(*m_server), &*m_store);
    VERIFY_OK(planInstall(again, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")}));
    const auto stored = again.locateArchives(plan->cdnConfig.archives);
    VERIFY_OK(stored);
    QVERIFY(stored->knowsLooseObjects());
    QCOMPARE(m_server->hitCount(indexPath(*build.fileIndex)), 1);
    // A prune that keeps the build's CDN config keeps its loose index too.
    StoreKeep keep;
    keep.cdnConfigs = {build.cdnConfig};
    keep.buildConfigs = {build.buildConfig};
    VERIFY_OK(m_store->prune(keep));
    QVERIFY(m_store->contains(StoreArea::Index, *build.fileIndex));
}

void TestFetch::withoutALooseIndexLooseObjectsAreGuessed()
{
    const test::SyntheticBuild build = test::makeBuild(looseFiles(), QStringLiteral("1.0.0.1"), 1, nullptr, false);
    QVERIFY(!build.fileIndex);
    test::serveBuild(*m_server, build);
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto plan = planInstall(network, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
    VERIFY_OK(plan);
    const auto locator = network.locateArchives(plan->cdnConfig.archives);
    VERIFY_OK(locator);
    QVERIFY(!locator->knowsLooseObjects());
    QVERIFY2(locator->looseNote().contains(QLatin1String("No loose-object index")), qPrintable(locator->looseNote()));
    net::Downloader downloader({m_server->base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, itemsOf(requestsOf(*plan), *locator), fetchOptions());
    QVERIFY(report.ok());
    QCOMPARE(report.looseListed, 0);
    QCOMPARE(report.looseGuessed, 3);
    QCOMPARE(m_store->usage()->index.objects, plan->cdnConfig.archives.size());
}

void TestFetch::anUnusableLooseIndexFallsBack_data()
{
    QTest::addColumn<QString>("how");
    QTest::addColumn<QString>("said");
    QTest::newRow("not found") << QStringLiteral("404") << QStringLiteral("not-found");
    QTest::newRow("a wrong byte") << QStringLiteral("corrupt") << QStringLiteral("does not match");
    QTest::newRow("cut short") << QStringLiteral("short") << QStringLiteral("loose-object index");
    QTest::newRow("over the byte budget") << QStringLiteral("bytes") << QStringLiteral("larger than");
    QTest::newRow("over the entry budget") << QStringLiteral("entries") << QStringLiteral("entries together");
}

void TestFetch::anUnusableLooseIndexFallsBack()
{
    QFETCH(QString, how);
    QFETCH(QString, said);
    const test::SyntheticBuild build = test::makeBuild(looseFiles(), QStringLiteral("1.0.0.1"), 1);
    test::serveBuild(*m_server, build);
    const QByteArray path = indexPath(*build.fileIndex);
    QByteArray body = build.whole.value(path);
    NetworkSourceOptions options = optionsFor(*m_server);
    if (how == u"404") {
        m_server->route(path, Script{.status = 404});
    } else if (how == u"corrupt") {
        body[100] = static_cast<char>(body.at(100) ^ 1);
        m_server->route(path, Script{.body = body});
    } else if (how == u"short") {
        m_server->route(path, Script{.body = body.left(body.size() - 1)});
    } else if (how == u"bytes") {
        qint64 archives = 0;
        for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
            if (it.key().endsWith(".index") && it.key() != path)
                archives += it.value().size();
        options.maxIndexBytesTotal = archives + body.size() - 1;
    } else {
        options.maxIndexEntriesTotal = 3;
    }
    NetworkSource network(options, &*m_store);
    const auto plan = planInstall(network, PlanRequest{QStringLiteral("eu"), QStringLiteral("enUS")});
    VERIFY_OK(plan);
    const auto locator = network.locateArchives(plan->cdnConfig.archives);
    VERIFY_OK(locator);
    QVERIFY(!locator->knowsLooseObjects());
    QVERIFY2(locator->looseNote().contains(QLatin1String("could not be used")) && locator->looseNote().contains(said),
             qPrintable(locator->looseNote()));
    // Nothing of it was kept, and the loose objects are still fetched (on a
    // guess), each proven by its keys.
    QVERIFY(!m_store->contains(StoreArea::Index, *build.fileIndex));
    net::Downloader downloader({m_server->base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, itemsOf(requestsOf(*plan), *locator), fetchOptions());
    QVERIFY(report.ok());
    QCOMPARE(report.looseGuessed, 3);
}

void TestFetch::anUnlistedObjectIsAskedForOnAGuess()
{
    // An object that the encoding table names but the CDN does not have:
    // no archive index and no loose-object index lists it.
    const test::SyntheticBuild build = test::makeBuild(looseFiles(), QStringLiteral("1.0.0.1"), 1);
    test::serveBuild(*m_server, build);
    const QByteArray missingContent(2000, 'm');
    const QByteArray missingEncoded = test::blteOf(missingContent);
    const ObjectRequest missing{md5Of(missingContent), test::blteKey(missingEncoded), quint64(missingContent.size()),
                                quint64(missingEncoded.size())};
    const QByteArray missingPath = "/" + cdnPath(QStringLiteral("tpr/hs"), CdnArea::Data, missing.encodingKey)->toLatin1();

    QList<Md5> archives;
    for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
        if (it.key().endsWith(".index") && it.key() != indexPath(*build.fileIndex))
            archives.append(*md5FromHex(QString::fromLatin1(it.key().mid(it.key().lastIndexOf('/') + 1).chopped(6))));
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto known = network.locate(archives, build.fileIndex);
    VERIFY_OK(known);
    const FetchItem item = locateItem(missing, *known);
    QVERIFY(item.unlisted);
    net::Downloader downloader({m_server->base(), m_server->base()}, quick());
    const FetchReport report = fetchContent(downloader, *m_store, {item}, fetchOptions());
    QVERIFY(!report.ok());
    QCOMPARE(report.unlisted, 1);
    QCOMPARE(report.looseGuessed, 1);
    QCOMPARE(report.requests, 1);
    QCOMPARE(report.failures.size(), 1);
    QCOMPARE(report.failures.first().kind, net::NetError::NotFound);
    QCOMPARE(m_server->hitCount(missingPath), 2);

    // Without the index the same object is asked for on a guess: a
    // not-found answer from every mirror (two here).
    const auto guessing = network.locate(archives, std::nullopt);
    VERIFY_OK(guessing);
    const FetchReport guessed = fetchContent(downloader, *m_store, {locateItem(missing, *guessing)}, fetchOptions());
    QVERIFY(!guessed.ok());
    QCOMPARE(guessed.looseGuessed, 1);
    QCOMPARE(m_server->hitCount(missingPath), 4);

    // An index that lags behind: the CDN has the object although no index
    // lists it. The guess finds it, and its keys prove it.
    {
        TestServer late;
        QVERIFY(late.listen());
        late.route(missingPath, Script{.body = missingEncoded});
        net::Downloader lateDownloader({late.base()}, quick());
        const FetchReport found = fetchContent(lateDownloader, *m_store, {item}, fetchOptions());
        QVERIFY2(found.ok(), qPrintable(found.failures.isEmpty() ? QString() : found.failures.first().message));
        QCOMPARE(found.unlisted, 1);
        QCOMPARE(*m_store->read(StoreArea::Content, missing.contentKey), missingContent);
    }
}

void TestFetch::aWrongLooseSizeNeverStoresAnything()
{
    // A loose-object index that is whole and named right but gives a wrong
    // size: where the plan has no size of its own the index's is used and
    // the object fails; it never enters the store. Where the plan has one,
    // the plan's wins.
    const test::SyntheticBuild build = test::makeBuild(looseFiles(), QStringLiteral("1.0.0.1"), 1);
    test::serveBuild(*m_server, build);
    QList<test::SyntheticObject> loose;
    for (const test::SyntheticObject &object : build.objects)
        if (object.loose) {
            loose.append(object);
            loose.last().encodedSize += 1;
        }
    Md5 wrongName{};
    const QByteArray wrong = test::looseObjectIndex(loose, wrongName);
    m_server->route(indexPath(wrongName), Script{.body = wrong});
    NetworkSource network(optionsFor(*m_server), &*m_store);
    const auto locator = network.locate({}, wrongName);
    VERIFY_OK(locator);
    QVERIFY(locator->knowsLooseObjects());
    net::Downloader downloader({m_server->base()}, quick());
    for (const test::SyntheticObject &object : loose) {
        const ObjectRequest withoutSize{object.contentKey, object.encodingKey, object.contentSize, std::nullopt};
        const FetchReport failed = fetchContent(downloader, *m_store, {locateItem(withoutSize, *locator)}, fetchOptions());
        QVERIFY(!failed.ok());
        QCOMPARE(failed.looseListed, 1);
        QVERIFY(!m_store->contains(StoreArea::Content, object.contentKey));
        const ObjectRequest withSize{object.contentKey, object.encodingKey, object.contentSize, object.encodedSize - 1};
        const FetchReport fetched = fetchContent(downloader, *m_store, {locateItem(withSize, *locator)}, fetchOptions());
        QVERIFY(fetched.ok());
        QVERIFY(m_store->contains(StoreArea::Content, object.contentKey));
    }
}

void TestFetch::aCancelStopsTheLooseIndex()
{
    const test::SyntheticBuild build = test::makeBuild(looseFiles(), QStringLiteral("1.0.0.1"), 1);
    test::serveBuild(*m_server, build);
    m_server->route(indexPath(*build.fileIndex), Script{.body = build.whole.value(indexPath(*build.fileIndex)), .headerDelayMs = 2000});
    CancelToken cancel;
    NetworkSourceOptions options = optionsFor(*m_server);
    options.cancel = &cancel;
    NetworkSource network(options, &*m_store);
    QTimer::singleShot(100, [&cancel] { cancel.cancel(); });
    QElapsedTimer clock;
    clock.start();
    const auto locator = network.locate({}, build.fileIndex);
    QVERIFY(!locator);
    QVERIFY2(locator.error().message.contains(QLatin1String("cancel")), qPrintable(locator.error().message));
    QVERIFY(clock.elapsed() < 1500);
    QVERIFY(!m_store->contains(StoreArea::Index, *build.fileIndex));
}

QTEST_GUILESS_MAIN(TestFetch)
#include "tst_fetch.moc"
