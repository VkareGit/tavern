// SPDX-License-Identifier: GPL-3.0-or-later
// Measurements of the content fetcher (src/fetch).
// The local server runs in a forked child process, so what is measured
// (wall time, the client's peak resident memory from /proc/self/status) is
// the client's alone.
//
//   fetchbench loose  --objects N --mb M [--parallel P]
//       N loose objects of M MB of content each; prints MB/s and VmHWM.
//   fetchbench members --objects N --kb K [--archives A] [--gap G]
//                      [--coalesce C] [--latency MS] [--parallel P]
//       N archive members of about K KB in A archives, G bytes apart,
//       fetched one request each (C < 0) or coalesced with gap allowance C;
//       the server waits MS before each answer, as a distant CDN would.
//   fetchbench real [--store DIR]
//       The one real-network smoke check: the two recorded archive indexes
//       (74 KB) and the three recorded sample objects (2.1 MB) from
//       Blizzard's CDN through NetworkSource and ContentFetcher, each
//       compared with the content key in the recording's index.json
//       (tests/fixtures.h; it needs that recording). It also
//       prints every CDN request's attempts and its body's speed from the
//       first byte, against the speed floor (net/request.h), so a
//       floor that cut a working line would show as a retry here.

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>

#include <zlib.h>

#include <csignal>
#include <map>
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>

#include "cdnurl.h"
#include "contentfetcher.h"
#include "fixtures.h"
#include "networksource.h"
#include "objectstore.h"
#include "testserver.h"

using namespace tavern;
using tavern::test::Script;
using tavern::test::TestServer;
using namespace std::chrono_literals;

namespace {

const QString dataPath = QStringLiteral("tpr/hs");

qint64 statusField(const char *name)
{
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly))
        return -1;
    for (const QByteArray &line : status.readAll().split('\n'))
        if (line.startsWith(name))
            return line.mid(qsizetype(qstrlen(name))).trimmed().split(' ').value(0).toLongLong();
    return -1;
}

void appendU32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

// Content of `size` bytes in 64 KiB chunks, alternately random (stored) and
// text (zlib), framed as BLTE. Returns the object and its request.
struct Generated {
    QByteArray encoded;
    ObjectRequest request;
};

Generated generate(qint64 size, quint32 seed)
{
    constexpr qint64 chunk = 64 * 1024;
    QRandomGenerator random(seed);
    QByteArray table;
    QByteArray body;
    QCryptographicHash content(QCryptographicHash::Md5);
    int count = 0;
    for (qint64 at = 0; at < size; at += chunk, ++count) {
        QByteArray part(qsizetype(std::min(chunk, size - at)), Qt::Uninitialized);
        QByteArray encoded;
        if (count % 2 == 0) {
            for (char &byte : part)
                byte = char(random.bounded(256));
            encoded = QByteArray(1, 'N') + part;
        } else {
            for (qsizetype n = 0; n < part.size(); ++n)
                part[n] = char('a' + (n * 13 + count) % 23);
            uLongf bound = compressBound(uLong(part.size()));
            QByteArray z(qsizetype(bound), Qt::Uninitialized);
            compress2(reinterpret_cast<Bytef *>(z.data()), &bound, reinterpret_cast<const Bytef *>(part.data()), uLong(part.size()), 1);
            z.resize(qsizetype(bound));
            encoded = QByteArray(1, 'Z') + z;
        }
        content.addData(part);
        appendU32(table, quint32(encoded.size()));
        appendU32(table, quint32(part.size()));
        const Md5 sum = md5Of(encoded);
        table.append(reinterpret_cast<const char *>(sum.data()), 16);
        body += encoded;
    }
    QByteArray header("BLTE");
    appendU32(header, quint32(12 + table.size()));
    header.append('\x0f');
    header.append(static_cast<char>((count >> 16) & 0xff));
    header.append(static_cast<char>((count >> 8) & 0xff));
    header.append(static_cast<char>(count & 0xff));
    header += table;
    Md5 contentKey{};
    const QByteArray digest = content.result();
    for (int i = 0; i < 16; ++i)
        contentKey[std::size_t(i)] = quint8(digest.at(i));
    Generated result;
    result.encoded = header + body;
    result.request = ObjectRequest{contentKey, md5Of(header), quint64(size), quint64(result.encoded.size())};
    return result;
}

QString option(const QStringList &arguments, const char *name, const QString &fallback)
{
    const qsizetype at = arguments.indexOf(QLatin1String(name));
    return at >= 0 && at + 1 < arguments.size() ? arguments.at(at + 1) : fallback;
}

struct Route {
    QByteArray path;
    Script script;
};

// Runs a TestServer with `routes` in a child process; returns its pid and
// port. The child lives until it is killed.
// Must be called before this process has a QCoreApplication: a child forked
// from a process with a running event dispatcher would share its wakeup
// descriptors, and the two event loops would steal each other's wakeups.
std::pair<pid_t, quint16> serve(const QList<Route> &routes, int &argc, char **argv)
{
    int pipeFds[2];
    if (::pipe(pipeFds) != 0)
        qFatal("pipe");
    const pid_t child = ::fork();
    if (child == 0) {
        ::close(pipeFds[0]);
        QCoreApplication application(argc, argv);
        TestServer server;
        if (!server.listen())
            ::_exit(2);
        for (const Route &route : routes)
            server.route(route.path, route.script);
        const quint16 port = quint16(server.base().port());
        if (::write(pipeFds[1], &port, sizeof port) != sizeof port)
            ::_exit(3);
        ::close(pipeFds[1]);
        QCoreApplication::exec();
        ::_exit(0);
    }
    ::close(pipeFds[1]);
    quint16 port = 0;
    if (::read(pipeFds[0], &port, sizeof port) != sizeof port)
        qFatal("the server did not start");
    ::close(pipeFds[0]);
    return {child, port};
}

net::Settings settingsWith(int parallel)
{
    net::Settings settings;
    settings.parallel = parallel;
    settings.retries = 1;
    settings.retryDelay = 50ms;
    return settings;
}

int report(const char *what, const FetchReport &result, qint64 rssBefore)
{
    const double seconds = double(result.elapsedMs) / 1000.0;
    std::printf("%s: %s, %lld files, %lld requests, %.1f MB content, %.1f MB received in %.2f s: %.1f MB/s content, %.0f files/s\n",
                what, result.ok() ? "ok" : "FAILED", static_cast<long long>(result.progress.filesDone), static_cast<long long>(result.requests),
                double(result.progress.bytesDone) / 1e6, double(result.progress.bytesReceived) / 1e6, seconds,
                double(result.progress.bytesDone) / 1e6 / std::max(seconds, 0.001), double(result.progress.filesDone) / std::max(seconds, 0.001));
    std::printf("memory: VmRSS before the fetch %lld kB, VmHWM (peak) %lld kB\n", static_cast<long long>(rssBefore),
                static_cast<long long>(statusField("VmHWM:")));
    for (const FetchFailure &failure : result.failures)
        std::printf("failure %s: %s\n", qPrintable(toHex(failure.contentKey)), qPrintable(failure.message));
    return result.ok() ? 0 : 1;
}

int runLoose(const QStringList &arguments, int &argc, char **argv)
{
    const int objects = option(arguments, "--objects", QStringLiteral("4")).toInt();
    const qint64 megabytes = option(arguments, "--mb", QStringLiteral("64")).toLongLong();
    const int parallel = option(arguments, "--parallel", QStringLiteral("4")).toInt();
    QList<Route> routes;
    QList<FetchItem> items;
    for (int i = 0; i < objects; ++i) {
        // Generated in this process before the fork; the copy the child
        // serves is its own, and this side drops its copy before measuring.
        Generated object = generate(megabytes << 20, quint32(i + 1));
        routes.append(Route{"/" + cdnPath(dataPath, CdnArea::Data, object.request.encodingKey)->toLatin1(), Script{.body = object.encoded}});
        items.append(FetchItem{object.request, {}});
    }
    const auto [child, port] = serve(routes, argc, argv);
    routes.clear();
    routes.squeeze();
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    auto store = ObjectStore::open(directory.filePath(QStringLiteral("store")));
    if (!store)
        qFatal("%s", qPrintable(store.error().message));
    net::Downloader downloader({QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port))}, settingsWith(parallel));
    FetchOptions options;
    options.cdnPath = dataPath;
    // HWM is a high-water mark: reset it (Linux 4.0+), so it counts the
    // fetch only, not the generation of the objects above.
    QFile clear(QStringLiteral("/proc/self/clear_refs"));
    if (clear.open(QIODevice::WriteOnly))
        clear.write("5");
    clear.close();
    const qint64 before = statusField("VmRSS:");
    const FetchReport result = fetchContent(downloader, *store, items, options);
    ::kill(child, SIGKILL);
    ::waitpid(child, nullptr, 0);
    return report("loose", result, before);
}

int runMembers(const QStringList &arguments, int &argc, char **argv)
{
    const int objects = option(arguments, "--objects", QStringLiteral("2000")).toInt();
    const qint64 kilobytes = option(arguments, "--kb", QStringLiteral("20")).toLongLong();
    const int archives = option(arguments, "--archives", QStringLiteral("4")).toInt();
    const qint64 gap = option(arguments, "--gap", QStringLiteral("0")).toLongLong();
    const qint64 coalesce = option(arguments, "--coalesce", QStringLiteral("-1")).toLongLong();
    const int latency = option(arguments, "--latency", QStringLiteral("0")).toInt();
    const int parallel = option(arguments, "--parallel", QStringLiteral("4")).toInt();
    QList<QByteArray> bodies(archives);
    QList<Md5> names;
    QList<FetchItem> items;
    QRandomGenerator random(7);
    for (int a = 0; a < archives; ++a)
        names.append(md5Of(QByteArray::number(a)));
    for (int i = 0; i < objects; ++i) {
        const int a = i % archives;
        const qint64 size = std::max<qint64>(64, qint64(random.bounded(quint32(2 * kilobytes * 1024))));
        Generated object = generate(size, quint32(1000 + i));
        const quint64 offset = quint64(bodies[a].size());
        bodies[a] += object.encoded;
        bodies[a] += QByteArray(qsizetype(gap), '\0');
        items.append(FetchItem{object.request, ArchiveLocation{names.at(a), offset, quint64(object.encoded.size())}});
    }
    QList<Route> routes;
    for (int a = 0; a < archives; ++a)
        routes.append(Route{"/" + cdnPath(dataPath, CdnArea::Data, names.at(a))->toLatin1(),
                            Script{.body = bodies.at(a), .headerDelayMs = latency}});
    const auto [child, port] = serve(routes, argc, argv);
    routes.clear();
    bodies.clear();
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    auto store = ObjectStore::open(directory.filePath(QStringLiteral("store")));
    if (!store)
        qFatal("%s", qPrintable(store.error().message));
    net::Downloader downloader({QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port))}, settingsWith(parallel));
    FetchOptions options;
    options.cdnPath = dataPath;
    options.coalesceGap = coalesce;
    const qint64 before = statusField("VmRSS:");
    const FetchReport result = fetchContent(downloader, *store, items, options);
    ::kill(child, SIGKILL);
    ::waitpid(child, nullptr, 0);
    return report("members", result, before);
}

int runReal(const QStringList &arguments, int &argc, char **argv)
{
    QCoreApplication application(argc, argv);
    QTemporaryDir temporary;
    const QString root = option(arguments, "--store", temporary.filePath(QStringLiteral("store")));
    auto store = ObjectStore::open(root);
    if (!store)
        qFatal("%s", qPrintable(store.error().message));
    if (!tavern::test::haveRecording()) {
        std::fprintf(stderr, "fetchbench real: %s\n", qPrintable(tavern::test::recordingMissing()));
        return 2;
    }
    const QJsonObject index =
        QJsonDocument::fromJson(tavern::test::recordedFile(QStringLiteral("index.json"))).object();
    // The CDN hosts and path the recorded cdns row gives for eu; taken from the recording so no patch-service request and no
    // 6.6 MB of encoding table and manifest is needed for this check.
    NetworkSourceOptions options;
    options.region = QStringLiteral("eu");
    options.cdnMirrors = {QUrl(QStringLiteral("http://level3.blizzard.com")), QUrl(QStringLiteral("http://eu.cdn.blizzard.com"))};
    options.cdnPath = index.value(QLatin1String("cdn_path")).toString();
    // Every progress signal, so the first byte of each body is timed.
    options.settings.progressInterval = std::chrono::milliseconds(0);
    NetworkSource network(options, &*store);
    // Every CDN request as it ends: its attempts, its history, and how long
    // its body took from the first byte (what the speed floor judges).
    struct Ended {
        qint64 bytes = 0;
        qint64 bodyMs = 0;
        int attempts = 0;
        QStringList history;
    };
    QList<Ended> ended;
    QElapsedTimer clock;
    clock.start();
    std::map<net::RequestId, qint64> firstByte;
    net::Downloader *cdn = *network.cdnDownloader();
    QObject::connect(cdn, &net::Downloader::progress, cdn, [&](net::RequestId id, qint64 received, qint64) {
        if (received > 0 && !firstByte.count(id))
            firstByte[id] = clock.elapsed();
    });
    QObject::connect(cdn, &net::Downloader::finished, cdn, [&](net::RequestId id, const net::Outcome &outcome) {
        const auto first = firstByte.find(id);
        ended.append(Ended{outcome.size, first == firstByte.end() ? 0 : clock.elapsed() - first->second, outcome.attempts,
                           outcome.history});
    });
    QList<Md5> archives;
    QList<ObjectRequest> objects;
    QList<QString> paths;
    for (const QJsonValue &value : index.value(QLatin1String("files")).toArray()) {
        const QJsonObject file = value.toObject();
        const QString role = file.value(QLatin1String("role")).toString();
        if (role == QLatin1String("selected archive index"))
            archives.append(*md5FromHex(file.value(QLatin1String("file")).toString().left(32)));
        if (role == QLatin1String("selected archive range") || role == QLatin1String("selected loose object")) {
            objects.append(ObjectRequest{*md5FromHex(file.value(QLatin1String("content_key")).toString()),
                                         *md5FromHex(file.value(QLatin1String("encoding_key")).toString()),
                                         quint64(file.value(QLatin1String("content_size")).toInteger()), std::nullopt});
            paths.append(file.value(QLatin1String("for_path")).toString());
        }
    }
    const auto locator = network.locateArchives(archives);
    if (!locator) {
        std::printf("indexes: %s\n", qPrintable(locator.error().message));
        return 1;
    }
    std::printf("indexes: %lld archives, %lld entries, proven by footer and stored\n", static_cast<long long>(locator->archiveCount()),
                static_cast<long long>(locator->entryCount()));
    QList<FetchItem> items;
    for (const ObjectRequest &object : objects)
        items.append(locateItem(object, *locator));
    FetchOptions fetchOptions;
    fetchOptions.cdnPath = options.cdnPath;
    const FetchReport result = fetchContent(**network.cdnDownloader(), *store, items, fetchOptions);
    for (qsizetype i = 0; i < items.size(); ++i) {
        const auto stored = store->read(StoreArea::Content, items.at(i).object.contentKey);
        std::printf("%s %s %s: %s, stored MD5 %s, %lld bytes\n", items.at(i).archive ? "member" : "loose ",
                    qPrintable(toHex(items.at(i).object.encodingKey)), qPrintable(paths.at(i)),
                    stored && md5Of(*stored) == items.at(i).object.contentKey ? "content key matches" : "MISMATCH",
                    stored ? qPrintable(toHex(md5Of(*stored))) : "-", stored ? static_cast<long long>(stored->size()) : -1LL);
    }
    std::printf("network requests: %lld for metadata, %lld for content; %lld body bytes received\n",
                static_cast<long long>(network.networkRequests()), static_cast<long long>(result.requests),
                static_cast<long long>(result.progress.bytesReceived));
    const net::Settings &settings = cdn->settings();
    const qint64 floor = settings.minLineSpeed / std::max(settings.parallel, 8);
    int retried = 0;
    for (const Ended &request : std::as_const(ended)) {
        // Bodies that took under 50 ms say nothing about speed.
        const double speed = request.bodyMs >= 50 ? double(request.bytes) * 1000.0 / double(request.bodyMs) : 0.0;
        std::printf("cdn request: %lld bytes, body %lld ms%s, %d attempt(s)\n", static_cast<long long>(request.bytes),
                    static_cast<long long>(request.bodyMs), speed > 0 ? qPrintable(QStringLiteral(" (%1 B/s)").arg(qint64(speed))) : "",
                    request.attempts);
        if (request.attempts > 1)
            ++retried;
        for (const QString &line : request.history)
            std::printf("  %s\n", qPrintable(line));
    }
    std::printf("speed floor: %lld B/s per request over %lld ms (parallel %d); %lld CDN requests, %d retried\n",
                static_cast<long long>(floor), static_cast<long long>(settings.minSpeedWindow.count()), settings.parallel,
                static_cast<long long>(ended.size()), retried);
    return report("real", result, statusField("VmRSS:"));
}

} // namespace

int main(int argc, char **argv)
{
    // No application yet: the local server is forked first (see serve()).
    QStringList arguments;
    for (int i = 0; i < argc; ++i)
        arguments.append(QString::fromLocal8Bit(argv[i]));
    const QString mode = arguments.value(1);
    if (mode == QLatin1String("loose"))
        return runLoose(arguments, argc, argv);
    if (mode == QLatin1String("members"))
        return runMembers(arguments, argc, argv);
    if (mode == QLatin1String("real"))
        return runReal(arguments, argc, argv);
    std::fprintf(stderr, "usage: fetchbench loose|members|real [options]; see fetchbench.cpp\n");
    return 2;
}
