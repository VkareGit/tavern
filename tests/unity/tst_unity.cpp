// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the Unity player installer (src/unity):
// every reader against packages, payloads and API answers generated in the
// shape of Unity's real ones (testpackages.h), checked against the numbers
// the generator declares, and against small hand-built inputs broken one
// way at a time; the extraction into a staging directory; and ensurePlayer
// against a local HTTP server (tests/net/testserver.h). The recorded*
// tests hold the hand-checked numbers of Unity's own excerpts for
// 6000.3.11f1, which are not part of the repository (tests/fixtures.h,
// tests/unity/record-excerpts), and skip with one line without them. The
// one test that talks to Unity's servers, onlineRealPackage, runs only with
// TAVERN_UNITY_ONLINE=1 (tests/unity/run --online).

#include <QtTest>

#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <functional>

#include <sys/stat.h>
#include <unistd.h>

#include "cpio.h"
#include "ensureplayer.h"
#include "fixtures.h"
#include "gzipstream.h"
#include "playerextract.h"
#include "playerfiles.h"
#include "releaseapi.h"
#include "testpackages.h"
#include "testserver.h"
#include "unityversion.h"
#include "xar.h"

using namespace tavern;
using namespace tavern::unity;
using namespace tavern::test;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

namespace {

QString sourcePath(const QString &relative) { return QStringLiteral(TAVERN_SOURCE_ROOT "/") + relative; }

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

const char *kindName(ErrorKind kind)
{
    switch (kind) {
    case ErrorKind::Malformed: return "Malformed";
    case ErrorKind::Unsupported: return "Unsupported";
    case ErrorKind::Mismatch: return "Mismatch";
    case ErrorKind::NotFound: return "NotFound";
    case ErrorKind::Ambiguous: return "Ambiguous";
    case ErrorKind::TooLarge: return "TooLarge";
    case ErrorKind::Io: return "Io";
    case ErrorKind::Network: return "Network";
    }
    return "?";
}

// A refusal: the call failed, with the kind expected. The message names the
// case, so one failing row of a table says which.
template <typename R>
bool refused(const R &result, ErrorKind kind, const QString &name, QString &why)
{
    if (result.ok()) {
        why = name + QStringLiteral(": accepted, expected ") + QLatin1String(kindName(kind));
        return false;
    }
    if (result.error().kind != kind) {
        why = name + QStringLiteral(": ") + QLatin1String(kindName(result.error().kind)) + QStringLiteral(" (")
            + result.error().message + QStringLiteral("), expected ") + QLatin1String(kindName(kind));
        return false;
    }
    return true;
}

#define REFUSED(result, kind, name)                                                                                    \
    do {                                                                                                               \
        QString why_;                                                                                                  \
        QVERIFY2(refused((result), (kind), (name), why_), qPrintable(why_));                                           \
    } while (false)

// Accepts every entry and records it.
class CollectSink : public CpioSink {
public:
    struct Item {
        CpioEntry entry;
        QByteArray data;
    };
    QList<Item> items;
    bool open = false;

    Result<bool> begin(const CpioEntry &entry) override
    {
        if (open)
            return makeError(ErrorKind::Malformed, QStringLiteral("begin before end"));
        items.append({entry, {}});
        open = true;
        return true;
    }
    Status data(QByteArrayView piece) override
    {
        items.last().data.append(piece);
        return {};
    }
    Status end() override
    {
        open = false;
        return {};
    }
};

// Feeds `bytes` to a fresh reader `step` bytes at a time.
Status readCpio(const QByteArray &bytes, qsizetype step, CollectSink &sink, CpioLimits limits = {})
{
    CpioReader reader(limits);
    for (qsizetype at = 0; at < bytes.size(); at += step) {
        const Status fed = reader.feed(QByteArrayView(bytes).sliced(at, std::min(step, bytes.size() - at)), sink);
        if (!fed)
            return fed;
    }
    return reader.finish();
}

Result<QByteArray> gunzip(const QByteArray &bytes, qsizetype step, GzipLimits limits = {})
{
    GzipDecoder decoder(limits);
    QByteArray out;
    const ByteSink sink = [&out](QByteArrayView piece) {
        out.append(piece);
        return Status();
    };
    for (qsizetype at = 0; at < bytes.size(); at += step) {
        const Status fed = decoder.feed(QByteArrayView(bytes).sliced(at, std::min(step, bytes.size() - at)), sink);
        if (!fed)
            return fed.error();
    }
    const Status done = decoder.finish();
    if (!done)
        return done.error();
    return out;
}

QByteArray md5Raw(const QByteArray &bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Md5); }

quint32 modeOf(const QString &path)
{
    struct stat status{};
    if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
        return 0xffffffffu;
    return quint32(status.st_mode) & 07777;
}

// Every file under `dir`, relative, sorted; hidden ones included.
QStringList treeOf(const QString &dir)
{
    QStringList files;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext())
        files << QDir(dir).relativeFilePath(it.next());
    files.sort();
    return files;
}

net::Settings quickNetwork()
{
    net::Settings settings;
    settings.retries = 0;
    settings.retryDelay = 10ms;
    settings.maxRetryDelay = 20ms;
    settings.retryJitter = 0;
    settings.connectTimeout = 3s;
    settings.stallTimeout = 3s;
    return settings;
}

// A local stand-in for Unity's API and CDN, serving one package per version.
struct FakeUnity {
    TestServer server;
    EnsureOptions options;

    FakeUnity()
    {
        if (!server.listen())
            qFatal("test server did not start");
        options.apiBase = server.base();
        options.allowHttp = true;
        options.network = quickNetwork();
    }

    static QByteArray apiPath(const QString &version)
    {
        return "/unity/editor/release/v1/releases?version=" + version.toLatin1();
    }
    static QByteArray packagePath(const QString &version)
    {
        return "/download_unity/0123456789ab/MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-"
            + version.toLatin1() + ".pkg";
    }

    // Serves `package` for `version`; the API names `md5Of` (default: the
    // package's own MD5).
    void publish(const QString &version, const QByteArray &package, std::optional<QByteArray> md5 = std::nullopt)
    {
        const QString url = server.base().toString() + QString::fromLatin1(packagePath(version));
        server.route(apiPath(version), Script{200, apiAnswer(version, url, package.size(), md5.value_or(md5Raw(package)))});
        server.route(packagePath(version), Script{200, package});
    }
};

} // namespace

class TestUnity : public QObject {
    Q_OBJECT

private slots:
    // --- AC1: the version from the game's files --------------------------------------------

    void versionOfReferenceGame()
    {
        const QString game = sourcePath(QStringLiteral("reference/game"));
        if (!QFileInfo::exists(game + QStringLiteral("/Bin/Hearthstone_Data/globalgamemanagers")))
            QSKIP("reference/game is not present");
        const auto version = requiredUnityVersion(game);
        QVERIFY2(version.ok(), version.ok() ? "" : qPrintable(version.error().message));
        QCOMPARE(*version, QStringLiteral("6000.3.11f1"));
        QFile file(game + QStringLiteral("/Bin/Hearthstone_Data/globalgamemanagers"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto header = parseSerializedHeader(file.read(128), file.size());
        QVERIFY(header.ok());
        QCOMPARE(header->format, 22u);
        QCOMPARE(header->platform, 2u);
        qInfo("reference/game: format %u version %s platform %u", header->format, qPrintable(header->unityVersion),
              header->platform);
    }

    void serializedHeaderReadsVersion()
    {
        const QByteArray file = serializedFile("6000.3.11f1", 1552);
        const auto header = parseSerializedHeader(file.first(128), file.size());
        QVERIFY(header.ok());
        QCOMPARE(header->unityVersion, QStringLiteral("6000.3.11f1"));
        // Exactly as long as the header: the version and platform at the end.
        const QByteArray tight = serializedFile("6000.0.0b16", 0);
        QVERIFY(parseSerializedHeader(tight, tight.size()).ok());
    }

    void serializedHeaderRefusals()
    {
        const QByteArray good = serializedFile("6000.3.11f1", 200);
        struct Case {
            const char *name;
            QByteArray bytes;
            qint64 size;
            ErrorKind kind;
        };
        QByteArray longVersion = serializedFile(QByteArray(70, '1'), 300);
        QByteArray unterminated = good.first(48) + QByteArray(80, '6');
        const Case cases[] = {
            {"empty", {}, 0, ErrorKind::Malformed},
            {"shorter than the format", good.first(10), 200, ErrorKind::Malformed},
            {"format 21", serializedFile("6000.3.11f1", 200, 21), 200, ErrorKind::Unsupported},
            {"format 9000", serializedFile("6000.3.11f1", 200, 9000), 200, ErrorKind::Unsupported},
            {"big-endian metadata", serializedFile("6000.3.11f1", 200, 22, 2, 1), 200, ErrorKind::Unsupported},
            {"file size differs", good, 201, ErrorKind::Mismatch},
            {"declared size differs", serializedFile("6000.3.11f1", 200, 22, 2, 0, 999), 200, ErrorKind::Mismatch},
            {"header cut before version", good.first(40), 200, ErrorKind::Malformed},
            {"version not terminated in 64 bytes", unterminated, 200, ErrorKind::Malformed},
            {"version too long", longVersion, longVersion.size(), ErrorKind::Malformed},
            {"version with a shell character", serializedFile("6000.3.11f1;x", 200), 200, ErrorKind::Malformed},
            {"version with a slash", serializedFile("../6000.3.11f1", 200), 200, ErrorKind::Malformed},
            {"empty version", serializedFile("", 200), 200, ErrorKind::Malformed},
            {"cut before the platform", good.first(48 + 12 + 2), 200, ErrorKind::Malformed},
            {"Linux platform (24)", serializedFile("6000.3.11f1", 200, 22, 24), 200, ErrorKind::Unsupported},
        };
        for (const Case &c : cases)
            REFUSED(parseSerializedHeader(c.bytes, c.size), c.kind, QLatin1String(c.name));
    }

    void gameVersionWitnesses()
    {
        QTemporaryDir game;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        QCOMPARE(*requiredUnityVersion(game.path()), QStringLiteral("6000.3.11f1"));
        // A witness naming another version is a broken install.
        QVERIFY(writeFile(game.path() + QStringLiteral("/Bin/Hearthstone_Data/resources.assets"),
                          serializedFile("6000.3.10f1", 300)));
        REFUSED(requiredUnityVersion(game.path()), ErrorKind::Mismatch, QStringLiteral("witness disagrees"));
        // A broken witness is an error, not skipped.
        QVERIFY(writeFile(game.path() + QStringLiteral("/Bin/Hearthstone_Data/resources.assets"), "garbage"));
        REFUSED(requiredUnityVersion(game.path()), ErrorKind::Malformed, QStringLiteral("broken witness"));
        QTemporaryDir empty;
        REFUSED(requiredUnityVersion(empty.path()), ErrorKind::NotFound, QStringLiteral("no game"));
    }

    // --- AC2: the release API ------------------------------------------------------------------

    void generatedApiAnswer()
    {
        const QString version = QStringLiteral("6000.3.11f1");
        const QString url = QStringLiteral("https://download.unity3d.com/download_unity/0a1b2c3d4e5f/MacEditorTargetInstaller/Generated.pkg");
        const QByteArray md5 = QCryptographicHash::hash("generated package", QCryptographicHash::Md5);
        const QByteArray json = apiAnswer(version, url, 81234567, md5, QStringLiteral("0a1b2c3d4e5f"));
        QCOMPARE(json, apiAnswer(version, url, 81234567, md5, QStringLiteral("0a1b2c3d4e5f")));
        const auto package = parseReleaseResponse(json, version);
        QVERIFY2(package.ok(), package.ok() ? "" : qPrintable(package.error().message));
        QCOMPARE(package->url.toString(), url);
        QCOMPARE(package->size, 81234567);
        QCOMPARE(toHex(package->md5), QString::fromLatin1(md5.toHex()));
        QCOMPARE(package->revision, QStringLiteral("0a1b2c3d4e5f"));
        REFUSED(parseReleaseResponse(json, QStringLiteral("6000.3.10f1")), ErrorKind::NotFound, QStringLiteral("other version"));
        QCOMPARE(releaseQueryPath(version), QStringLiteral("unity/editor/release/v1/releases?version=6000.3.11f1"));
        // The shape the generator promises, the one the real answer has: the
        // release's fields, five editors, linux-mono in both macOS ones (the
        // package) and both Windows ones (an installer the parser skips),
        // and the fields of every module.
        const QJsonObject root = QJsonDocument::fromJson(json).object();
        QCOMPARE(root.keys(), (QStringList{u"limit"_s, u"offset"_s, u"results"_s, u"total"_s}));
        const QJsonObject release = root[u"results"_s].toArray()[0].toObject();
        QCOMPARE(release.keys(), (QStringList{u"downloads"_s, u"recommended"_s, u"releaseDate"_s, u"releaseNotes"_s, u"shortRevision"_s,
                                              u"skuFamily"_s, u"stream"_s, u"thirdPartyNotices"_s, u"unityHubDeepLink"_s, u"version"_s}));
        QStringList editors, linuxMono;
        for (const QJsonValue &download : release[u"downloads"_s].toArray()) {
            const QString editor = download[u"platform"_s].toString() + u' ' + download[u"architecture"_s].toString();
            editors << editor;
            for (const QJsonValue &module : download[u"modules"_s].toArray()) {
                QCOMPARE(module.toObject().keys(),
                         (QStringList{u"category"_s, u"description"_s, u"destination"_s, u"downloadSize"_s, u"hidden"_s, u"id"_s,
                                      u"installedSize"_s, u"integrity"_s, u"name"_s, u"noHeadlessEditorSupport"_s, u"preSelected"_s,
                                      u"required"_s, u"slug"_s, u"subModules"_s, u"type"_s, u"url"_s}));
                if (module[u"id"_s].toString() == u"linux-mono")
                    linuxMono << editor + u' ' + module[u"type"_s].toString();
            }
        }
        QCOMPARE(editors, (QStringList{u"LINUX X86_64"_s, u"MAC_OS ARM64"_s, u"MAC_OS X86_64"_s, u"WINDOWS ARM64"_s, u"WINDOWS X86_64"_s}));
        QCOMPARE(linuxMono, (QStringList{u"MAC_OS ARM64 PKG"_s, u"MAC_OS X86_64 PKG"_s, u"WINDOWS ARM64 EXE"_s, u"WINDOWS X86_64 EXE"_s}));
    }

    void recordedApiAnswer()
    {
        TAVERN_REQUIRE_UNITY_RECORDING();
        const QByteArray json = unityRecordedFile(QStringLiteral("release-api.json"));
        QCOMPARE(json.size(), 103223);
        const auto package = parseReleaseResponse(json, QStringLiteral("6000.3.11f1"));
        QVERIFY2(package.ok(), package.ok() ? "" : qPrintable(package.error().message));
        QCOMPARE(package->url.toString(), QStringLiteral("https://download.unity3d.com/download_unity/3000ef702840/"
                                                         "MacEditorTargetInstaller/UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg"));
        QCOMPARE(package->size, 81319771);
        QCOMPARE(toHex(package->md5), QStringLiteral("1b7cffe49317cb53d85ddfd78dae79dc"));
        QCOMPARE(package->revision, QStringLiteral("3000ef702840"));
        REFUSED(parseReleaseResponse(json, QStringLiteral("6000.3.10f1")), ErrorKind::NotFound, QStringLiteral("other version"));
        QCOMPARE(releaseQueryPath(QStringLiteral("6000.3.11f1")), QStringLiteral("unity/editor/release/v1/releases?version=6000.3.11f1"));
    }

    void integrityValues()
    {
        QCOMPARE(toHex(*md5FromIntegrity(u"md5-G3z/5JMXy1PYXd/Xja553A==")), QStringLiteral("1b7cffe49317cb53d85ddfd78dae79dc"));
        REFUSED(md5FromIntegrity(u"sha256-G3z/5JMXy1PYXd/Xja553A=="), ErrorKind::Unsupported, QStringLiteral("sha256"));
        REFUSED(md5FromIntegrity(u""), ErrorKind::Unsupported, QStringLiteral("empty"));
        REFUSED(md5FromIntegrity(u"md5-G3z/5JMXy1PYXd/Xja553A="), ErrorKind::Malformed, QStringLiteral("short"));
        REFUSED(md5FromIntegrity(u"md5-G3z/5JMXy1PYXd/Xja55!A=="), ErrorKind::Malformed, QStringLiteral("not base64"));
        REFUSED(md5FromIntegrity(u"md5-G3z/5JMXy1PYXd/Xja553Ab="), ErrorKind::Malformed, QStringLiteral("17 bytes"));
    }

    void apiRefusals()
    {
        const QString version = QStringLiteral("6000.3.11f1");
        const QByteArray generated = apiAnswer(version, QStringLiteral("https://download.unity3d.com/download_unity/0a1b2c3d4e5f/Generated.pkg"),
                                               81234567, QCryptographicHash::hash("generated package", QCryptographicHash::Md5));
        const QJsonObject root = QJsonDocument::fromJson(generated).object();
        // Applies `change` to every linux-mono module of the macOS editors
        // (or only the first one with `firstOnly`).
        auto withModule = [&](const std::function<void(QJsonObject &)> &change, bool firstOnly = false) {
            QJsonObject copy = root;
            QJsonArray results = copy[QStringLiteral("results")].toArray();
            QJsonObject release = results[0].toObject();
            QJsonArray downloads = release[QStringLiteral("downloads")].toArray();
            bool changed = false;
            for (qsizetype d = 0; d < downloads.size(); ++d) {
                QJsonObject download = downloads[d].toObject();
                if (download[QStringLiteral("platform")].toString() != u"MAC_OS")
                    continue;
                QJsonArray modules = download[QStringLiteral("modules")].toArray();
                for (qsizetype m = 0; m < modules.size(); ++m) {
                    QJsonObject module = modules[m].toObject();
                    if (module[QStringLiteral("id")].toString() != u"linux-mono" || (firstOnly && changed))
                        continue;
                    change(module);
                    changed = true;
                    modules[m] = module;
                }
                download[QStringLiteral("modules")] = modules;
                downloads[d] = download;
            }
            release[QStringLiteral("downloads")] = downloads;
            results[0] = release;
            copy[QStringLiteral("results")] = results;
            return QJsonDocument(copy).toJson();
        };
        auto withRelease = [&](const std::function<void(QJsonObject &)> &change) {
            QJsonObject copy = root;
            QJsonArray results = copy[QStringLiteral("results")].toArray();
            QJsonObject release = results[0].toObject();
            change(release);
            results[0] = release;
            copy[QStringLiteral("results")] = results;
            return QJsonDocument(copy).toJson();
        };
        auto withResults = [&](const QJsonArray &results) {
            QJsonObject copy = root;
            copy[QStringLiteral("results")] = results;
            return QJsonDocument(copy).toJson();
        };
        const QJsonValue release = root[QStringLiteral("results")].toArray()[0];
        QJsonObject otherRelease = release.toObject();
        otherRelease[QStringLiteral("version")] = QStringLiteral("6000.3.10f1");

        struct Case {
            const char *name;
            QByteArray json;
            ErrorKind kind;
        };
        const Case cases[] = {
            {"not JSON", "{\"results\": [", ErrorKind::Malformed},
            {"an array", "[]", ErrorKind::Malformed},
            {"no results", "{\"total\": 0}", ErrorKind::Malformed},
            {"empty results", withResults({}), ErrorKind::NotFound},
            {"only another version", withResults({otherRelease}), ErrorKind::NotFound},
            {"the version twice", withResults({release, release}), ErrorKind::Ambiguous},
            {"no shortRevision", withRelease([](QJsonObject &r) { r.remove(QStringLiteral("shortRevision")); }), ErrorKind::Malformed},
            {"bad shortRevision", withRelease([](QJsonObject &r) { r[QStringLiteral("shortRevision")] = QStringLiteral("3000ef70284/"); }), ErrorKind::Malformed},
            {"no downloads", withRelease([](QJsonObject &r) { r.remove(QStringLiteral("downloads")); }), ErrorKind::Malformed},
            {"no MAC_OS editor", withRelease([](QJsonObject &r) {
                 QJsonArray kept;
                 for (const QJsonValue &d : r[QStringLiteral("downloads")].toArray())
                     if (d[QStringLiteral("platform")].toString() != u"MAC_OS")
                         kept.append(d);
                 r[QStringLiteral("downloads")] = kept;
             }), ErrorKind::NotFound},
            {"no linux-mono", withModule([](QJsonObject &m) { m[QStringLiteral("id")] = QStringLiteral("linux-mono-gone"); }), ErrorKind::NotFound},
            {"type EXE", withModule([](QJsonObject &m) { m[QStringLiteral("type")] = QStringLiteral("EXE"); }), ErrorKind::Unsupported},
            {"architectures disagree", withModule([](QJsonObject &m) { m[QStringLiteral("url")] = QStringLiteral("https://download.unity3d.com/other.pkg"); }, true), ErrorKind::Ambiguous},
            {"sizes disagree", withModule([](QJsonObject &m) { m[QStringLiteral("downloadSize")] = QJsonObject{{QStringLiteral("value"), 5}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}; }, true), ErrorKind::Ambiguous},
            {"http url", withModule([](QJsonObject &m) { m[QStringLiteral("url")] = QStringLiteral("http://download.unity3d.com/x.pkg"); }), ErrorKind::Malformed},
            {"not a .pkg", withModule([](QJsonObject &m) { m[QStringLiteral("url")] = QStringLiteral("https://download.unity3d.com/x.exe"); }), ErrorKind::Malformed},
            {"url not a string", withModule([](QJsonObject &m) { m[QStringLiteral("url")] = 5; }), ErrorKind::Malformed},
            {"no downloadSize", withModule([](QJsonObject &m) { m.remove(QStringLiteral("downloadSize")); }), ErrorKind::Malformed},
            {"size in KB", withModule([](QJsonObject &m) { m[QStringLiteral("downloadSize")] = QJsonObject{{QStringLiteral("value"), 81319771}, {QStringLiteral("unit"), QStringLiteral("KB")}}; }), ErrorKind::Malformed},
            {"size a string", withModule([](QJsonObject &m) { m[QStringLiteral("downloadSize")] = QJsonObject{{QStringLiteral("value"), QStringLiteral("81319771")}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}; }), ErrorKind::Malformed},
            {"size fractional", withModule([](QJsonObject &m) { m[QStringLiteral("downloadSize")] = QJsonObject{{QStringLiteral("value"), 1.5}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}; }), ErrorKind::Malformed},
            {"size zero", withModule([](QJsonObject &m) { m[QStringLiteral("downloadSize")] = QJsonObject{{QStringLiteral("value"), 0}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}; }), ErrorKind::Malformed},
            {"size 5 GB", withModule([](QJsonObject &m) { m[QStringLiteral("downloadSize")] = QJsonObject{{QStringLiteral("value"), 5e9}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}; }), ErrorKind::TooLarge},
            {"no integrity", withModule([](QJsonObject &m) { m.remove(QStringLiteral("integrity")); }), ErrorKind::Unsupported},
            {"sha256 integrity", withModule([](QJsonObject &m) { m[QStringLiteral("integrity")] = QStringLiteral("sha256-abc"); }), ErrorKind::Unsupported},
            {"linux-mono twice", withRelease([](QJsonObject &r) {
                 QJsonArray downloads = r[QStringLiteral("downloads")].toArray();
                 for (qsizetype d = 0; d < downloads.size(); ++d) {
                     QJsonObject download = downloads[d].toObject();
                     if (download[QStringLiteral("platform")].toString() != u"MAC_OS")
                         continue;
                     QJsonArray modules = download[QStringLiteral("modules")].toArray();
                     for (const QJsonValue &m : download[QStringLiteral("modules")].toArray())
                         if (m[QStringLiteral("id")].toString() == u"linux-mono")
                             modules.append(m);
                     download[QStringLiteral("modules")] = modules;
                     downloads[d] = download;
                 }
                 r[QStringLiteral("downloads")] = downloads;
             }), ErrorKind::Ambiguous},
        };
        for (const Case &c : cases)
            REFUSED(parseReleaseResponse(c.json, version), c.kind, QLatin1String(c.name));
        // http is only for the local test server, and only when asked for.
        ReleaseParseOptions local;
        local.allowHttp = true;
        QVERIFY(parseReleaseResponse(withModule([](QJsonObject &m) { m[QStringLiteral("url")] = QStringLiteral("http://127.0.0.1:1/x.pkg"); }), version, local).ok());
    }

    // --- xar ----------------------------------------------------------------------------------

    void generatedXarToc()
    {
        const UnityPackage package = unityPackage(gzipOf(payloadHead()));
        QCOMPARE(package.file, unityPackage(gzipOf(payloadHead())).file);
        // The head alone (header, compressed TOC, TOC checksum) is enough
        // to read the table of contents, as it is for the installer.
        QCOMPARE(quint64(package.head.size()), 28 + package.tocCompressed + 20);
        const auto archive = parseXarArchive(package.head);
        QVERIFY2(archive.ok(), archive.ok() ? "" : qPrintable(archive.error().message));
        QCOMPARE(archive->header.tocCompressed, package.tocCompressed);
        QCOMPARE(archive->header.tocUncompressed, package.tocUncompressed);
        QCOMPARE(archive->heapOffset, package.heapOffset);
        QCOMPARE(archive->toc.files.size(), std::size_t(package.tocFiles));
        QCOMPARE(package.tocFiles, 10);
        // The signature blocks' <offset> and <size> are skipped, not taken
        // for the TOC checksum's.
        QCOMPARE(archive->toc.checksumOffset, 0u);
        QCOMPARE(archive->toc.checksumSize, 20u);
        QStringList paths;
        for (const XarFile &file : archive->toc.files)
            paths << file.path + u' ' + file.type;
        QCOMPARE(paths, (QStringList{u"PlugIns file"_s, u"Distribution file"_s, u"Resources directory"_s,
                                     u"Resources/background.tiff file"_s, u"Resources/Welcome.rtf file"_s,
                                     u"TargetSupport.pkg.tmp directory"_s, u"TargetSupport.pkg.tmp/Bom file"_s,
                                     u"TargetSupport.pkg.tmp/Payload file"_s, u"TargetSupport.pkg.tmp/Scripts file"_s,
                                     u"TargetSupport.pkg.tmp/PackageInfo file"_s}));
        const auto payload = findComponentPayload(archive->toc);
        QVERIFY(payload.ok());
        QCOMPARE(payload->path, package.payloadPath);
        QCOMPARE(payload->data->offset, package.payloadOffset);
        QCOMPARE(payload->data->length, quint64(package.payload.size()));
        QCOMPARE(payload->data->size, quint64(package.payload.size()));
        QCOMPARE(payload->data->encoding, QStringLiteral("application/octet-stream"));
        QCOMPARE(payload->data->extracted->digest, package.payloadSha1);
        QCOMPARE(payload->data->archived->digest, package.payloadSha1);
        // The whole file reads the same, and the Payload's bytes lie where
        // the TOC says.
        const auto whole = parseXarArchive(package.file);
        QVERIFY(whole.ok());
        QCOMPARE(whole->toc.files.size(), std::size_t(package.tocFiles));
        QCOMPARE(package.file.mid(qsizetype(package.heapOffset + package.payloadOffset), package.payload.size()), package.payload);
        // The XML on its own parses to the same table.
        const auto toc = parseXarToc(package.tocXml);
        QVERIFY(toc.ok());
        QCOMPARE(toc->files.size(), std::size_t(package.tocFiles));
        QCOMPARE(quint64(package.tocXml.size()), package.tocUncompressed);
    }

    void recordedXarToc()
    {
        TAVERN_REQUIRE_UNITY_RECORDING();
        const QByteArray head = unityRecordedFile(QStringLiteral("xar-head.bin"));
        QCOMPARE(head.size(), 4921);
        const auto archive = parseXarArchive(head);
        QVERIFY2(archive.ok(), archive.ok() ? "" : qPrintable(archive.error().message));
        QCOMPARE(archive->header.tocCompressed, 4873u);
        QCOMPARE(archive->header.tocUncompressed, 17062u);
        QCOMPARE(archive->heapOffset, 4901u);
        QCOMPARE(archive->toc.files.size(), std::size_t(10));
        const auto payload = findComponentPayload(archive->toc);
        QVERIFY(payload.ok());
        QCOMPARE(payload->path, QStringLiteral("TargetSupport.pkg.tmp/Payload"));
        QCOMPARE(payload->data->offset, 39096u);
        QCOMPARE(payload->data->length, 81227201u);
        QCOMPARE(payload->data->size, 81227201u);
        QCOMPARE(payload->data->encoding, QStringLiteral("application/octet-stream"));
        QCOMPARE(payload->data->extracted->digest.toHex(), QByteArray("6c0b05b718005e3ffdeb6a859d58722b775d8869"));
        // The xml on its own parses to the same table.
        const QByteArray xml = unityRecordedFile(QStringLiteral("xar-toc.xml"));
        QCOMPARE(xml.size(), 17062);
        const auto toc = parseXarToc(xml);
        QVERIFY(toc.ok());
        QCOMPARE(toc->files.size(), std::size_t(10));
    }

    void xarRefusals()
    {
        const QByteArray payload = gzipOf(cpioOdc(playerItems("a")));
        const QByteArray xml = xarTocXml(payload.size(), sha1Hex(payload));
        const QByteArray good = xarFile(xml, payload);
        QVERIFY(parseXarArchive(good).ok());
        QVERIFY(findComponentPayload(parseXarArchive(good)->toc).ok());
        auto patched = [&](qsizetype at, QByteArray bytes) {
            QByteArray copy = good;
            copy.replace(at, bytes.size(), bytes);
            return copy;
        };
        auto withXml = [&](const QByteArray &from, const QByteArray &to) {
            QByteArray changed = xml;
            changed.replace(from, to);
            return xarFile(changed, payload);
        };
        QByteArray wrongChecksum = good;
        wrongChecksum[28 + zlibOf(xml).size()] = char(wrongChecksum[28 + zlibOf(xml).size()] ^ 1);
        QByteArray tocNotZlib = good;
        tocNotZlib[28] = '\0';
        QByteArray deep = "<?xml version=\"1.0\"?><xar><toc><checksum style=\"sha1\"><offset>0</offset><size>20</size></checksum>";
        for (int i = 0; i < 40; ++i)
            deep += "<file><name>d</name>";
        for (int i = 0; i < 40; ++i)
            deep += "</file>";
        deep += "</toc></xar>";
        QByteArray many = "<?xml version=\"1.0\"?><xar><toc><checksum style=\"sha1\"><offset>0</offset><size>20</size></checksum>";
        for (int i = 0; i < 10001; ++i)
            many += "<file><name>f</name></file>";
        many += "</toc></xar>";
        // A TOC that inflates to one byte more than the header says.
        QByteArray sizeLies = good;
        const quint64 shorter = quint64(xml.size() - 1);
        for (int i = 0; i < 8; ++i)
            sizeLies[16 + i] = char((shorter >> (8 * (7 - i))) & 0xff);

        struct Case {
            const char *name;
            QByteArray file;
            ErrorKind kind;
        };
        const Case cases[] = {
            {"empty", {}, ErrorKind::Malformed},
            {"no magic", patched(0, "xaR!"), ErrorKind::Malformed},
            {"header size 20", patched(4, QByteArray("\x00\x14", 2)), ErrorKind::Malformed},
            {"version 2", patched(6, QByteArray("\x00\x02", 2)), ErrorKind::Unsupported},
            {"no TOC checksum algorithm", xarFile(xml, payload, 0), ErrorKind::Unsupported},
            {"md5 TOC checksum", xarFile(xml, payload, 2), ErrorKind::Unsupported},
            {"TOC 2 MiB compressed", patched(8, QByteArray("\x00\x00\x00\x00\x00\x20\x00\x00", 8)), ErrorKind::TooLarge},
            {"TOC 5 MiB inflated", patched(16, QByteArray("\x00\x00\x00\x00\x00\x50\x00\x00", 8)), ErrorKind::TooLarge},
            {"TOC checksum wrong", wrongChecksum, ErrorKind::Mismatch},
            {"TOC not zlib", tocNotZlib, ErrorKind::Malformed},
            {"TOC longer than declared", sizeLies, ErrorKind::Malformed},
            {"file cut inside the TOC", good.first(40), ErrorKind::Malformed},
            {"file cut before the checksum", good.first(28 + zlibOf(xml).size() + 5), ErrorKind::Malformed},
            {"not XML", withXml("<xar>", "<xar"), ErrorKind::Malformed},
            {"root is not xar", withXml("<xar>", "<rax>").replace("</xar>", "</rax>"), ErrorKind::Malformed},
            {"a DTD", withXml("<xar>", "<!DOCTYPE xar [<!ENTITY e \"x\">]><xar>"), ErrorKind::Malformed},
            {"an entity", withXml("<name>Payload</name><name>Payload</name><name>Payload</name>", "<name>&e;</name>"), ErrorKind::Malformed},
            {"two different names", withXml("<name>Payload</name><name>Payload</name><name>Payload</name>", "<name>Payload</name><name>Other</name>"), ErrorKind::Malformed},
            {"a name with a slash", withXml("<name>TargetSupport.pkg.tmp</name><name>TargetSupport.pkg.tmp</name>", "<name>a/b</name>"), ErrorKind::Malformed},
            {"a name ..", withXml("<name>TargetSupport.pkg.tmp</name><name>TargetSupport.pkg.tmp</name>", "<name>..</name>"), ErrorKind::Malformed},
            {"a file without a name", withXml("<name>Distribution</name>", ""), ErrorKind::Malformed},
            {"a name of 300 bytes", withXml("<name>Distribution</name>", "<name>" + QByteArray(300, 'n') + "</name>"), ErrorKind::TooLarge},
            {"two data elements", withXml("<mode>0644</mode>", "<data><offset>0</offset><length>1</length><size>1</size><encoding style=\"x\"/></data>"), ErrorKind::Malformed},
            {"offset not a number", withXml("<offset>20</offset><size>" + QByteArray::number(payload.size()), "<offset>-20</offset><size>" + QByteArray::number(payload.size())), ErrorKind::Malformed},
            {"offset over 2^64", withXml("<offset>20</offset><size>" + QByteArray::number(payload.size()), "<offset>99999999999999999999</offset><size>" + QByteArray::number(payload.size())), ErrorKind::Malformed},
            {"data without encoding", withXml("<length>" + QByteArray::number(payload.size()) + "</length><encoding style=\"application/octet-stream\"/>", "<length>" + QByteArray::number(payload.size()) + "</length>"), ErrorKind::Malformed},
            {"digest of wrong length", withXml("<extracted-checksum style=\"sha1\">" + sha1Hex(payload), "<extracted-checksum style=\"sha1\">" + sha1Hex(payload).chopped(2)), ErrorKind::Malformed},
            {"digest not hex", withXml("<extracted-checksum style=\"sha1\">" + sha1Hex(payload).chopped(1), "<extracted-checksum style=\"sha1\">" + sha1Hex(payload).chopped(1) + "g"), ErrorKind::Malformed},
            {"no TOC checksum element", withXml("<checksum style=\"sha1\"><offset>0</offset><size>20</size></checksum>", ""), ErrorKind::Malformed},
            {"TOC checksum md5 style", withXml("<checksum style=\"sha1\">", "<checksum style=\"md5\">"), ErrorKind::Unsupported},
            {"TOC checksum outside the file", withXml("<checksum style=\"sha1\"><offset>0</offset>", "<checksum style=\"sha1\"><offset>99999999</offset>"), ErrorKind::Malformed},
            {"nested 40 deep", xarFile(deep, payload), ErrorKind::TooLarge},
            {"10001 files", xarFile(many, payload), ErrorKind::TooLarge},
        };
        for (const Case &c : cases)
            REFUSED(parseXarArchive(c.file), c.kind, QLatin1String(c.name));

        // Payload lookup.
        auto tocOf = [&](const QByteArray &changedXml) { return parseXarToc(changedXml); };
        QByteArray noPayload = xml;
        noPayload.replace("<name>Payload</name><name>Payload</name><name>Payload</name>", "<name>Bom</name>");
        REFUSED(findComponentPayload(*tocOf(noPayload)), ErrorKind::NotFound, QStringLiteral("no Payload"));
        QByteArray topLevelPayload = xml;
        topLevelPayload.replace("<name>Distribution</name>", "<name>Payload</name>");
        topLevelPayload.replace("<name>Payload</name><name>Payload</name><name>Payload</name>", "<name>Bom</name>");
        REFUSED(findComponentPayload(*tocOf(topLevelPayload)), ErrorKind::NotFound, QStringLiteral("Payload at the top"));
        QByteArray twoComponents = xml;
        const qsizetype start = twoComponents.indexOf("  <file id=\"1\">");
        const qsizetype end = twoComponents.indexOf(" </toc>");
        QByteArray component = twoComponents.mid(start, end - start);
        twoComponents.insert(end, component.replace("TargetSupport.pkg.tmp", "Other.pkg"));
        REFUSED(findComponentPayload(*tocOf(twoComponents)), ErrorKind::Ambiguous, QStringLiteral("two components"));
        QByteArray payloadDirectory = xml;
        payloadDirectory.replace("<mode>0644</mode><type>file</type>", "<type>directory</type>");
        REFUSED(findComponentPayload(*tocOf(payloadDirectory)), ErrorKind::Malformed, QStringLiteral("Payload is a directory"));
    }

    // --- gzip ---------------------------------------------------------------------------------

    void gzipStreams()
    {
        QByteArray data;
        for (int i = 0; i < 20000; ++i)
            data += QByteArray::number(i * 7919) + ' ';
        for (const quint8 flags : {quint8(0), quint8(0x04 | 0x08 | 0x10 | 0x02), quint8(0x01)}) {
            const QByteArray member = gzipOf(data, flags);
            for (const qsizetype step : {qsizetype(1), qsizetype(7), qsizetype(4096), member.size()}) {
                const auto out = gunzip(member, step);
                QVERIFY2(out.ok(), out.ok() ? "" : qPrintable(out.error().message));
                QCOMPARE(*out, data);
            }
        }
        // An empty member is a valid one.
        QCOMPARE(*gunzip(gzipOf({}), 3), QByteArray());
    }

    void gzipRefusals()
    {
        const QByteArray data = QByteArray("payload ").repeated(5000);
        const QByteArray good = gzipOf(data);
        auto patched = [&](qsizetype at, char byte) {
            QByteArray copy = good;
            copy[at] = byte;
            return copy;
        };
        QByteArray badHeaderCrc = gzipOf(data, 0x02);
        badHeaderCrc[10] = char(badHeaderCrc[10] ^ 0xff);
        QByteArray longName = good.first(3) + char(0x08) + good.mid(4, 6) + QByteArray(2000, 'n') + '\0' + good.mid(10);
        QByteArray corrupt = good;
        corrupt[20] = char(corrupt[20] ^ 0x55);
        corrupt[21] = char(corrupt[21] ^ 0x55);
        struct Case {
            const char *name;
            QByteArray bytes;
            ErrorKind kind;
        };
        const Case cases[] = {
            {"empty", {}, ErrorKind::Malformed},
            {"no magic", patched(1, char(0x8c)), ErrorKind::Malformed},
            {"method 7", patched(2, 7), ErrorKind::Unsupported},
            {"reserved flag", patched(3, char(0x20)), ErrorKind::Malformed},
            {"header CRC wrong", badHeaderCrc, ErrorKind::Mismatch},
            {"name over 1024 bytes", longName, ErrorKind::TooLarge},
            {"cut in the header", good.first(5), ErrorKind::Malformed},
            {"cut in the data", good.first(good.size() / 2), ErrorKind::Malformed},
            {"cut in the trailer", good.chopped(3), ErrorKind::Malformed},
            {"CRC-32 wrong", patched(good.size() - 8, char(good.at(good.size() - 8) ^ 1)), ErrorKind::Mismatch},
            {"length wrong", patched(good.size() - 4, char(good.at(good.size() - 4) ^ 1)), ErrorKind::Mismatch},
            {"bytes after the member", good + "x", ErrorKind::Malformed},
            {"a second member", good + good, ErrorKind::Malformed},
            {"corrupt deflate data", corrupt, ErrorKind::Malformed},
        };
        for (const Case &c : cases) {
            REFUSED(gunzip(c.bytes, 1), c.kind, QLatin1String(c.name) + QStringLiteral(" (byte by byte)"));
            REFUSED(gunzip(c.bytes, std::max<qsizetype>(1, c.bytes.size())), c.kind, QLatin1String(c.name));
        }
        // What is decoded before an error reaches the sink the same way
        // whether the input comes whole or byte by byte (found by
        // fuzz_cpio: bytes of the call that hit the error were dropped).
        for (const QByteArray &broken : {corrupt, good.chopped(3)}) {
            QByteArray wholeOut, byteOut;
            for (const qsizetype step : {broken.size(), qsizetype(1)}) {
                QByteArray &out = step == 1 ? byteOut : wholeOut;
                GzipDecoder decoder;
                const ByteSink sink = [&out](QByteArrayView piece) {
                    out.append(piece);
                    return Status();
                };
                for (qsizetype at = 0; at < broken.size(); at += step)
                    if (!decoder.feed(QByteArrayView(broken).sliced(at, std::min(step, broken.size() - at)), sink))
                        break;
            }
            QCOMPARE(wholeOut, byteOut);
        }
        // The output cap holds however small the input: 40 MB of zeros
        // compress to about 40 KB.
        GzipLimits small;
        small.maxOutput = 1 << 20;
        REFUSED(gunzip(gzipOf(QByteArray(40 << 20, '\0')), 4096, small), ErrorKind::TooLarge, QStringLiteral("zip bomb"));
        // A sink's error stops the decoder and stays.
        GzipDecoder decoder;
        const ByteSink refuse = [](QByteArrayView) { return Status(makeError(ErrorKind::TooLarge, QStringLiteral("sink full"))); };
        REFUSED(decoder.feed(good, refuse), ErrorKind::TooLarge, QStringLiteral("sink error"));
        REFUSED(decoder.finish(), ErrorKind::TooLarge, QStringLiteral("sticky error"));
    }

    // --- cpio ---------------------------------------------------------------------------------

    void generatedPayloadHead()
    {
        const QList<CpioItem> items = payloadHeadItems();
        const QByteArray head = payloadHead();
        QCOMPARE(head.size() % 512, 0);
        QVERIFY(head.size() < 32768);
        for (const qsizetype step : {qsizetype(1), qsizetype(77), head.size()}) {
            CollectSink sink;
            const Status read = readCpio(head, step, sink);
            QVERIFY2(read.ok(), read.ok() ? "" : qPrintable(read.error().message));
            QCOMPARE(sink.items.size(), items.size());
            for (qsizetype i = 0; i < items.size(); ++i) {
                const QByteArray stored = items[i].name;
                const QString name = stored == "." ? QString() : QString::fromUtf8(stored.mid(2));
                QCOMPARE(sink.items[i].entry.name, name);
                QCOMPARE(sink.items[i].entry.mode, items[i].mode);
                QCOMPARE(sink.items[i].entry.nlink, items[i].nlink);
                QCOMPARE(sink.items[i].entry.size, quint64(items[i].data.size()));
                QCOMPARE(sink.items[i].data, items[i].data);
            }
        }
        // What the generator promises: the real head's first four entries,
        // then the odd ones.
        QCOMPARE(items[0].name, QByteArray("."));
        QCOMPARE(items[1].name, QByteArray("./modules.asset"));
        QCOMPARE(items[3].name, QByteArray("./Tools/Pram"));
        QCOMPARE(items[3].mode, 040755u);
        QStringList kinds;
        qsizetype longest = 0;
        for (const CpioItem &item : items) {
            kinds << QString::number(item.mode, 8);
            longest = std::max(longest, item.name.size());
        }
        for (const char *mode : {"104755", "100444", "100600", "41777", "120755", "10600"})
            QVERIFY2(kinds.contains(QLatin1String(mode)), mode);
        QVERIFY(longest > 800);
        // Through gzip, the chain the payload goes through, in pieces.
        const auto inflated = gunzip(gzipOf(head), 333);
        QVERIFY(inflated.ok());
        QCOMPARE(*inflated, head);
    }

    void recordedCpioHead()
    {
        TAVERN_REQUIRE_UNITY_RECORDING();
        const QByteArray head = unityRecordedFile(QStringLiteral("cpio-head.cpio"));
        QCOMPARE(head.size(), 12802);
        for (const qsizetype step : {qsizetype(1), qsizetype(77), head.size()}) {
            CollectSink sink;
            const Status read = readCpio(head, step, sink);
            QVERIFY2(read.ok(), read.ok() ? "" : qPrintable(read.error().message));
            QCOMPARE(sink.items.size(), 4);
            QCOMPARE(sink.items[0].entry.name, QString());
            QCOMPARE(sink.items[1].entry.name, QStringLiteral("modules.asset"));
            QCOMPARE(sink.items[1].entry.size, 11864u);
            QCOMPARE(sink.items[1].data.size(), 11864);
            QCOMPARE(sink.items[1].entry.mode, 0100644u);
            QCOMPARE(sink.items[3].entry.name, QStringLiteral("Tools/Pram"));
            QCOMPARE(sink.items[3].entry.mode, 040755u);
        }
    }

    void cpioHandBuilt()
    {
        const QByteArray archive = cpioOdc(playerItems("t"));
        CollectSink whole, bytes;
        QVERIFY(readCpio(archive, archive.size(), whole).ok());
        QVERIFY(readCpio(archive, 1, bytes).ok());
        QCOMPARE(whole.items.size(), playerItems("t").size());
        for (qsizetype i = 0; i < whole.items.size(); ++i) {
            QCOMPARE(whole.items[i].entry.name, bytes.items[i].entry.name);
            QCOMPARE(whole.items[i].data, bytes.items[i].data);
        }
        QCOMPARE(whole.items[4].entry.name, QLatin1String(playerFiles[0].source));
        QCOMPARE(whole.items[4].data, playerContent("t", 0));
        // A symlink entry comes through as what it is; the reader creates
        // nothing.
        const auto link = std::find_if(whole.items.begin(), whole.items.end(),
                                       [](const CollectSink::Item &i) { return i.entry.name.endsWith(QLatin1String("libdecor-0.so.0")); });
        QVERIFY(link != whole.items.end());
        QCOMPARE(link->entry.mode & cpioTypeMask, cpioTypeSymlink);
    }

    void cpioRefusals()
    {
        const QList<CpioItem> one{{"./a", 0100644, "data"}};
        const QByteArray good = cpioOdc(one);
        auto withName = [](const QByteArray &name) { return cpioOdc({{name, 0100644, "x"}}); };
        auto field = [&](qsizetype at, const QByteArray &bytes) {
            QByteArray copy = good;
            copy.replace(at, bytes.size(), bytes);
            return copy;
        };
        QByteArray binary = good;
        binary[0] = char(0xc7);
        binary[1] = char(0x71);
        QByteArray garbageAfter = good;
        garbageAfter[garbageAfter.size() - 1] = 'x';
        QByteArray trailerWithData = cpioOdc(one, false) + odcHeader(0, 1, 11, 2) + QByteArray("TRAILER!!!", 11) + "xx";
        QByteArray unterminated = odcHeader(0100644, 1, 4, 1) + "./ax" + "x" + cpioOdc({}, true);
        QByteArray nameWithZero = odcHeader(0100644, 1, 5, 1) + QByteArray("./a\0b", 5) + "x" + cpioOdc({}, true);
        QByteArray notUtf8 = withName("./\xff\xfe");
        QByteArray emptyName = odcHeader(0100644, 1, 1, 0) + QByteArray(1, '\0') + cpioOdc({}, true);
        QByteArray longName = withName("./" + QByteArray(1100, 'n'));
        QList<CpioItem> manyItems;
        for (int i = 0; i < 101; ++i)
            manyItems.append({"./f" + QByteArray::number(i), 0100644, {}});
        struct Case {
            const char *name;
            QByteArray bytes;
            ErrorKind kind;
            CpioLimits limits;
        };
        CpioLimits few;
        few.maxEntries = 100;
        CpioLimits tight;
        tight.maxTotalData = 3;
        CpioLimits shortPadding;
        shortPadding.maxTrailingPadding = 100;
        const Case cases[] = {
            {"empty", {}, ErrorKind::Malformed, {}},
            {"newc magic", field(0, "070701"), ErrorKind::Unsupported, {}},
            {"newc crc magic", field(0, "070702"), ErrorKind::Unsupported, {}},
            {"old binary", binary, ErrorKind::Unsupported, {}},
            {"garbage", field(0, "hello!"), ErrorKind::Malformed, {}},
            {"non-octal field", field(18, "1006x4"), ErrorKind::Malformed, {}},
            {"space in a field", field(59, "    04"), ErrorKind::Malformed, {}},
            {"empty name", emptyName, ErrorKind::Malformed, {}},
            {"name over 1024", longName, ErrorKind::TooLarge, {}},
            {"absolute name", withName("/etc/passwd"), ErrorKind::Malformed, {}},
            {"dot-dot first", withName("../evil"), ErrorKind::Malformed, {}},
            {"dot-dot inside", withName("./Variations/../../evil"), ErrorKind::Malformed, {}},
            {"empty component", withName("./a//b"), ErrorKind::Malformed, {}},
            {"dot component", withName("./a/./b"), ErrorKind::Malformed, {}},
            {"zero in the name", nameWithZero, ErrorKind::Malformed, {}},
            {"name not terminated", unterminated, ErrorKind::Malformed, {}},
            {"name not UTF-8", notUtf8, ErrorKind::Malformed, {}},
            {"too many entries", cpioOdc(manyItems), ErrorKind::TooLarge, few},
            {"too much data", good, ErrorKind::TooLarge, tight},
            {"data after the trailer", garbageAfter, ErrorKind::Malformed, {}},
            {"padding over the limit", good + QByteArray(200, '\0'), ErrorKind::TooLarge, shortPadding},
            {"no trailer", cpioOdc(one, false), ErrorKind::Malformed, {}},
            {"cut in a header", good.first(40), ErrorKind::Malformed, {}},
            {"cut in the data", cpioOdc({{"./a", 0100644, QByteArray(100, 'd')}}, false).first(150), ErrorKind::Malformed, {}},
            {"trailer with data", trailerWithData, ErrorKind::Malformed, {}},
        };
        for (const Case &c : cases) {
            CollectSink a, b;
            REFUSED(readCpio(c.bytes, std::max<qsizetype>(1, c.bytes.size()), a, c.limits), c.kind, QLatin1String(c.name));
            REFUSED(readCpio(c.bytes, 1, b, c.limits), c.kind, QLatin1String(c.name) + QStringLiteral(" (byte by byte)"));
        }
    }

    // --- extraction into staging -------------------------------------------------------------

    void extractsTheSixFiles()
    {
        QTemporaryDir work;
        QList<CpioItem> items = playerItems("x");
        // A setuid bit and group write must not survive.
        items[5].mode = 0106775;
        const QString package = work.filePath(QStringLiteral("p.pkg"));
        QVERIFY(writeFile(package, playerPackage(items)));
        const QString staging = work.filePath(QStringLiteral("staging"));
        QVERIFY(QDir().mkpath(staging));
        const auto files = extractPlayer(package, staging);
        QVERIFY2(files.ok(), files.ok() ? "" : qPrintable(files.error().message));
        QCOMPARE(files->size(), playerFiles.size());
        QStringList expected;
        for (std::size_t i = 0; i < playerFiles.size(); ++i) {
            const ExtractedFile &file = (*files)[i];
            QCOMPARE(file.target, QLatin1String(playerFiles[i].target));
            const QString path = staging + QLatin1Char('/') + file.target;
            QCOMPARE(readFile(path), playerContent("x", int(i)));
            QCOMPARE(file.size, playerContent("x", int(i)).size());
            QCOMPARE(toHex(file.md5), QString::fromLatin1(md5Raw(playerContent("x", int(i))).toHex()));
            const quint32 wantMode = i == 2 ? 0644u : 0755u;
            QCOMPARE(file.mode, wantMode);
            QCOMPARE(modeOf(path), wantMode);
            expected << file.target;
        }
        expected.sort();
        // Nothing else was written: no Managed dll, no debug file, no link.
        QCOMPARE(treeOf(staging), expected);
    }

    void extractRefusals()
    {
        auto replaced = [](int index, const CpioItem &with) {
            QList<CpioItem> items = playerItems("r");
            items[index] = with;
            return items;
        };
        const QByteArray v = "./Variations/linux64_player_nondevelopment_mono/";
        QList<CpioItem> duplicate = playerItems("r");
        duplicate.append({v + "UnityPlayer.so", 0100755, "second copy"});
        QList<CpioItem> missing = playerItems("r");
        missing.removeAt(8);
        QList<CpioItem> evil = playerItems("r");
        evil.insert(1, {"./../../escaped", 0100644, "outside"});

        const QByteArray payload = gzipOf(cpioOdc(playerItems("r")));
        auto withXml = [&](const QByteArray &from, const QByteArray &to) {
            QByteArray xml = xarTocXml(payload.size(), sha1Hex(payload));
            xml.replace(from, to);
            return xarFile(xml, payload);
        };
        const QByteArray length = QByteArray::number(payload.size());
        const UnityPackage generated = unityPackage(payload);
        QByteArray flipped = generated.file;
        // The Payload's last bytes are the gzip trailer's length field; the
        // files after it in the heap stay as they are.
        const qsizetype trailer = qsizetype(generated.heapOffset + generated.payloadOffset) + payload.size() - 3;
        flipped[trailer] = char(flipped[trailer] ^ 1);

        struct Case {
            const char *name;
            QByteArray package;
            ErrorKind kind;
        };
        const Case cases[] = {
            {"target is a symlink", playerPackage(replaced(5, {v + "UnityPlayer.so", 0120777, "/etc/passwd"})), ErrorKind::Unsupported},
            {"target is a directory", playerPackage(replaced(4, {v + "LinuxPlayer", 040755, {}})), ErrorKind::Unsupported},
            {"target is a device", playerPackage(replaced(4, {v + "LinuxPlayer", 020644, {}})), ErrorKind::Unsupported},
            {"target is a hard link", playerPackage(replaced(4, {v + "LinuxPlayer", 0100755, "x", 2})), ErrorKind::Unsupported},
            {"target twice", playerPackage(duplicate), ErrorKind::Ambiguous},
            {"target missing", playerPackage(missing), ErrorKind::NotFound},
            {"a path escaping the archive", playerPackage(evil), ErrorKind::Malformed},
            {"payload compressed by xar", withXml("<encoding style=\"application/octet-stream\"/><offset>20</offset>", "<encoding style=\"application/x-gzip\"/><offset>20</offset>"), ErrorKind::Unsupported},
            {"length differs from size", withXml("<size>" + length + "</size><extracted", "<size>1" + length + "</size><extracted"), ErrorKind::Malformed},
            {"payload past the end", withXml("<offset>20</offset><size>" + length, "<offset>21</offset><size>" + length), ErrorKind::Malformed},
            {"no extracted checksum", withXml("<extracted-checksum style=\"sha1\">" + sha1Hex(payload) + "</extracted-checksum>", ""), ErrorKind::Unsupported},
            {"checksums differ", withXml("<archived-checksum style=\"sha1\">" + sha1Hex(payload), "<archived-checksum style=\"sha1\">" + sha1Hex("other")), ErrorKind::Malformed},
            {"payload SHA-1 wrong", withXml("<extracted-checksum style=\"sha1\">" + sha1Hex(payload) + "</extracted-checksum><archived-checksum style=\"sha1\">" + sha1Hex(payload), "<extracted-checksum style=\"sha1\">" + sha1Hex("other") + "</extracted-checksum><archived-checksum style=\"sha1\">" + sha1Hex("other")), ErrorKind::Mismatch},
            {"a flipped payload byte", flipped, ErrorKind::Mismatch},
            {"not a xar", "PK\x03\x04 not a package at all, just some bytes", ErrorKind::Malformed},
        };
        for (const Case &c : cases) {
            QTemporaryDir work;
            const QString package = work.filePath(QStringLiteral("p.pkg"));
            QVERIFY(writeFile(package, c.package));
            const QString staging = work.filePath(QStringLiteral("staging"));
            QVERIFY(QDir().mkpath(staging));
            REFUSED(extractPlayer(package, staging), c.kind, QLatin1String(c.name));
            // Whatever failed, nothing landed outside the staging directory.
            QCOMPARE(treeOf(work.path()).filter(QRegularExpression(QStringLiteral("^(?!staging/)"))), QStringList{QStringLiteral("p.pkg")});
        }
        // A file too large for the limit.
        QTemporaryDir work;
        QVERIFY(writeFile(work.filePath(QStringLiteral("p.pkg")), playerPackage(playerItems("r"))));
        ExtractLimits tiny;
        tiny.maxFileBytes = 100;
        // A file already at a target name in staging (or a planted link) is
        // not written through.
        QVERIFY(writeFile(work.filePath(QStringLiteral("s1/Bin/Hearthstone.x86_64")), "planted"));
        REFUSED(extractPlayer(work.filePath(QStringLiteral("p.pkg")), work.filePath(QStringLiteral("s1"))), ErrorKind::Io, QStringLiteral("target exists in staging"));
        QVERIFY(QDir().mkpath(work.filePath(QStringLiteral("s2"))));
        REFUSED(extractPlayer(work.filePath(QStringLiteral("p.pkg")), work.filePath(QStringLiteral("s2")), tiny), ErrorKind::TooLarge, QStringLiteral("file over the limit"));
        REFUSED(extractPlayer(work.filePath(QStringLiteral("missing.pkg")), work.path()), ErrorKind::Io, QStringLiteral("no package"));
    }

    // --- ensurePlayer: AC2 and AC4 ------------------------------------------------------------

    void ensureInstallsThenDoesNothing()
    {
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));

        const EnsureOutcome first = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(first.ok(), qPrintable(first.error.message));
        QCOMPARE(first.report->action, EnsureAction::Installed);
        QCOMPARE(first.report->version, QStringLiteral("6000.3.11f1"));
        QCOMPARE(first.report->bytesDownloaded, package.size());
        for (std::size_t i = 0; i < playerFiles.size(); ++i) {
            const QString path = game.filePath(QLatin1String(playerFiles[i].target));
            QCOMPARE(readFile(path), playerContent("A", int(i)));
            QCOMPARE(modeOf(path), i == 2 ? 0644u : 0755u);
        }
        // The game holds the two version files, the six player files and the
        // marker; the cache is empty.
        QStringList expected{QStringLiteral(".tavern-unity-player.json"),
                             QStringLiteral("Bin/Hearthstone_Data/globalgamemanagers"),
                             QStringLiteral("Bin/Hearthstone_Data/level0")};
        for (const PlayerFile &file : playerFiles)
            expected << QLatin1String(file.target);
        expected.sort();
        QCOMPARE(treeOf(game.path()), expected);
        QCOMPARE(treeOf(cache.path()), QStringList());
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
        const auto marker = readPlayerMarker(game.path());
        QVERIFY(marker.ok());
        QCOMPARE(marker->version, QStringLiteral("6000.3.11f1"));

        // Second call: no network at all.
        const int apiHits = unity.server.hitCount(FakeUnity::apiPath(QStringLiteral("6000.3.11f1")));
        const int packageHits = unity.server.hitCount(FakeUnity::packagePath(QStringLiteral("6000.3.11f1")));
        const EnsureOutcome second = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(second.ok(), qPrintable(second.error.message));
        QCOMPARE(second.report->action, EnsureAction::AlreadyInstalled);
        QCOMPARE(unity.server.hitCount(FakeUnity::apiPath(QStringLiteral("6000.3.11f1"))), apiHits);
        QCOMPARE(unity.server.hitCount(FakeUnity::packagePath(QStringLiteral("6000.3.11f1"))), packageHits);
        QCOMPARE(treeOf(game.path()), expected);
    }

    void ensureReplacesOnVersionChange()
    {
        FakeUnity unity;
        unity.publish(QStringLiteral("6000.3.11f1"), playerPackage(playerItems("A")));
        unity.publish(QStringLiteral("6000.3.12f1"), playerPackage(playerItems("B")));
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        QVERIFY(ensurePlayer(game.path(), cache.path(), unity.options).ok());

        // Blizzard ships a game built with a new Unity: only the game files
        // change, and the next call replaces the player by itself.
        QVERIFY(writeGameVersion(game.path(), "6000.3.12f1"));
        QStringList log;
        EnsureOptions options = unity.options;
        options.log = [&log](const QString &line) { log << line; };
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), options);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QCOMPARE(outcome.report->action, EnsureAction::Replaced);
        QCOMPARE(outcome.report->previousVersion, QStringLiteral("6000.3.11f1"));
        QCOMPARE(outcome.report->version, QStringLiteral("6000.3.12f1"));
        for (std::size_t i = 0; i < playerFiles.size(); ++i)
            QCOMPARE(readFile(game.filePath(QLatin1String(playerFiles[i].target))), playerContent("B", int(i)));
        QCOMPARE(readPlayerMarker(game.path())->version, QStringLiteral("6000.3.12f1"));
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
        qInfo("%s", qPrintable(log.join(QStringLiteral("\n    "))));
    }

    void ensureRepairsAChangedFile()
    {
        FakeUnity unity;
        unity.publish(QStringLiteral("6000.3.11f1"), playerPackage(playerItems("A")));
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        QVERIFY(ensurePlayer(game.path(), cache.path(), unity.options).ok());
        const QString player = game.filePath(QStringLiteral("Bin/UnityPlayer.so"));
        QVERIFY(writeFile(player, "changed"));
        EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QCOMPARE(outcome.report->action, EnsureAction::Repaired);
        QCOMPARE(readFile(player), playerContent("A", 1));
        // A lost execute bit counts as a change too.
        QVERIFY(QFile::setPermissions(game.filePath(QStringLiteral("Bin/Hearthstone.x86_64")),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther));
        outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(outcome.ok());
        QCOMPARE(outcome.report->action, EnsureAction::Repaired);
        QCOMPARE(modeOf(game.filePath(QStringLiteral("Bin/Hearthstone.x86_64"))), 0755u);
    }

    void ensureResumesAnInterruptedDownload()
    {
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        unity.options.rangeBytes = 1000;
        QVERIFY(package.size() > 4000);
        const QByteArray path = FakeUnity::packagePath(QStringLiteral("6000.3.11f1"));
        // Three ranges arrive, then the CDN fails.
        unity.server.route(path, QList<Script>{Script{200, package}, Script{200, package}, Script{200, package}, Script{503}});
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        const EnsureOutcome failedOnce = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!failedOnce.ok());
        QCOMPARE(failedOnce.network, net::NetError::ServerError);
        const QString part = cache.filePath(QStringLiteral("unity-player/6000.3.11f1/UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg.part"));
        QCOMPARE(QFileInfo(part).size(), 3000);
        QVERIFY(!QFileInfo::exists(game.filePath(QLatin1String(playerMarkerName))));

        unity.server.route(path, Script{200, package});
        const EnsureOutcome resumed = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(resumed.ok(), qPrintable(resumed.error.message));
        QVERIFY(resumed.report->resumed);
        QCOMPARE(resumed.report->bytesDownloaded, package.size() - 3000);
        // Every request after the failure asked for the bytes after 3000.
        const QList<Hit> hits = unity.server.hits(path);
        QCOMPARE(hits[4].range, QByteArray("bytes=3000-3999"));
        QCOMPARE(readFile(game.filePath(QStringLiteral("Bin/UnityPlayer.so"))), playerContent("A", 1));
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
    }

    void ensureWithoutRangeSupport()
    {
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        Script ignoring{200, package};
        ignoring.honourRange = false;
        unity.server.route(FakeUnity::packagePath(QStringLiteral("6000.3.11f1")), ignoring);
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QCOMPARE(outcome.report->bytesDownloaded, package.size());
        QCOMPARE(readFile(game.filePath(QStringLiteral("Bin/Hearthstone.x86_64"))), playerContent("A", 0));
    }

    void ensureRefusesAPackageWithAnotherMd5()
    {
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package, md5Raw("something else"));
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!outcome.ok());
        QCOMPARE(outcome.error.kind, ErrorKind::Mismatch);
        QCOMPARE(outcome.network, net::NetError::None);
        // Neither the bad download nor any player file is left.
        QCOMPARE(treeOf(cache.path()), QStringList());
        QCOMPARE(treeOf(game.path()), (QStringList{QStringLiteral("Bin/Hearthstone_Data/globalgamemanagers"),
                                                   QStringLiteral("Bin/Hearthstone_Data/level0")}));
    }

    void ensureKeepsTheOldPlayerWhenTheNewPackageIsBroken()
    {
        FakeUnity unity;
        unity.publish(QStringLiteral("6000.3.11f1"), playerPackage(playerItems("A")));
        QList<CpioItem> broken = playerItems("B");
        broken.removeAt(5);
        unity.publish(QStringLiteral("6000.3.12f1"), playerPackage(broken));
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        QVERIFY(ensurePlayer(game.path(), cache.path(), unity.options).ok());
        QVERIFY(writeGameVersion(game.path(), "6000.3.12f1"));
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!outcome.ok());
        QCOMPARE(outcome.error.kind, ErrorKind::NotFound);
        // The old player and its marker are untouched; no staging is left.
        QCOMPARE(readPlayerMarker(game.path())->version, QStringLiteral("6000.3.11f1"));
        QCOMPARE(readFile(game.filePath(QStringLiteral("Bin/UnityPlayer.so"))), playerContent("A", 1));
        QCOMPARE(treeOf(game.path()).filter(QStringLiteral("staging")), QStringList());
    }

    void ensureReusesAVerifiedDownload()
    {
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        // A directory where the player file must go stops the install after
        // the download.
        QVERIFY(QDir().mkpath(game.filePath(QStringLiteral("Bin/UnityPlayer.so"))));
        EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!outcome.ok());
        QVERIFY(QDir(game.filePath(QStringLiteral("Bin/UnityPlayer.so"))).removeRecursively());
        // The CDN is gone now; the verified package in the cache is enough.
        unity.server.route(FakeUnity::packagePath(QStringLiteral("6000.3.11f1")), Script{404});
        outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QVERIFY(outcome.report->cacheReused);
        QCOMPARE(outcome.report->bytesDownloaded, 0);
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
    }

    void ensureClearsTheCacheWhenThePlayerIsAlreadyInstalled()
    {
        // Stopped after the files and the marker are placed but before step
        // 7 (as by a SIGKILL there), the complete package stays in the cache.
        // The next call finds the player installed and must clear it then.
        FakeUnity unity;
        unity.publish(QStringLiteral("6000.3.11f1"), playerPackage(playerItems("A")));
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        EnsureOptions options = unity.options;
        QStringList visited;
        options.checkpoint = [&visited](QStringView point) -> Status {
            visited.append(point.toString());
            if (point == u"player-placed")
                return makeError(ErrorKind::Io, QStringLiteral("stopped at player-placed"));
            return {};
        };
        const EnsureOutcome stopped = ensurePlayer(game.path(), cache.path(), options);
        QVERIFY(!stopped.ok());
        QCOMPARE(visited, (QStringList{QStringLiteral("player-downloaded"), QStringLiteral("player-placed")}));
        QVERIFY(readPlayerMarker(game.path()).ok());
        QCOMPARE(treeOf(cache.path()).size(), 1);
        const int packageHits = unity.server.hitCount(FakeUnity::packagePath(QStringLiteral("6000.3.11f1")));
        const EnsureOutcome again = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(again.ok(), qPrintable(again.error.message));
        QCOMPARE(again.report->action, EnsureAction::AlreadyInstalled);
        QVERIFY(again.report->cleanupWarning.isEmpty());
        QCOMPARE(unity.server.hitCount(FakeUnity::packagePath(QStringLiteral("6000.3.11f1"))), packageHits);
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
        // A stale partial download of another version goes the same way.
        QVERIFY(writeFile(cache.filePath(QStringLiteral("unity-player/2022.3.1f1/old.pkg.part")), "old"));
        QVERIFY(ensurePlayer(game.path(), cache.path(), unity.options).ok());
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
    }

    void aLinkAtThePartFileIsNotWrittenThrough_data()
    {
        QTest::addColumn<bool>("ranges");
        QTest::newRow("ranges") << true;
        QTest::newRow("whole") << false;
    }
    void aLinkAtThePartFileIsNotWrittenThrough()
    {
        // A symbolic link planted at the resumable
        // package's .part name (or at the finished package's name) must not
        // send the download's bytes into the file it names: the link is
        // removed as a link and the download starts again in the cache.
        QFETCH(bool, ranges);
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        unity.options.rangeBytes = 1000;
        if (!ranges) {
            Script ignoring{200, package};
            ignoring.honourRange = false;
            unity.server.route(FakeUnity::packagePath(QStringLiteral("6000.3.11f1")), ignoring);
        }
        QTemporaryDir game, cache, elsewhere;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        const QString directory = cache.filePath(QStringLiteral("unity-player/6000.3.11f1"));
        QVERIFY(QDir().mkpath(directory));
        const QString name = QStringLiteral("UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg");
        const QByteArray outside(3000, 'x');
        QVERIFY(writeFile(elsewhere.filePath(QStringLiteral("outside.part")), outside));
        QVERIFY(writeFile(elsewhere.filePath(QStringLiteral("outside.pkg")), outside));
        QVERIFY(QFile::link(elsewhere.filePath(QStringLiteral("outside.part")), directory + u'/' + name + QStringLiteral(".part")));
        QVERIFY(QFile::link(elsewhere.filePath(QStringLiteral("outside.pkg")), directory + u'/' + name));
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QCOMPARE(readFile(elsewhere.filePath(QStringLiteral("outside.part"))), outside);
        QCOMPARE(readFile(elsewhere.filePath(QStringLiteral("outside.pkg"))), outside);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        QVERIFY(!outcome.report->resumed);
        QCOMPARE(outcome.report->bytesDownloaded, package.size());
        QCOMPARE(readFile(game.filePath(QStringLiteral("Bin/UnityPlayer.so"))), playerContent("A", 1));
    }

    void aSharedPartFileIsNotWrittenThrough()
    {
        // The .part file of the download is a second name
        // of a file of mine (a hard link). Resuming would append the
        // download's bytes to my file, and starting over would truncate it:
        // the download must start again in a file of its own and leave mine
        // as it was.
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        unity.options.rangeBytes = 1000;
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        const QString directory = cache.filePath(QStringLiteral("unity-player/6000.3.11f1"));
        QVERIFY(QDir().mkpath(directory));
        const QString name = QStringLiteral("UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg");
        const QString mine = cache.filePath(QStringLiteral("mine.bin"));
        for (const QByteArray &prefix : {package.left(3000), QByteArray(package.size() + 10, 'x')}) {
            QVERIFY(writeFile(mine, prefix));
            QVERIFY(::link(QFile::encodeName(mine).constData(), QFile::encodeName(directory + u'/' + name + QStringLiteral(".part")).constData()) == 0);
            const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
            QCOMPARE(readFile(mine), prefix);
            QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
            QVERIFY(!outcome.report->resumed);
            QCOMPARE(readFile(game.filePath(QStringLiteral("Bin/UnityPlayer.so"))), playerContent("A", 1));
            QVERIFY(QFile::remove(game.filePath(QLatin1String(playerMarkerName))));
            QVERIFY(QDir().mkpath(directory));
        }
    }

    void extractionReadsThePackageThatWasVerified()
    {
        // The finished package is replaced after it was
        // hashed (between the download and the extraction). The player
        // installed must be the package that was verified, not what the
        // name holds now.
        FakeUnity unity;
        const QByteArray package = playerPackage(playerItems("A"));
        unity.publish(QStringLiteral("6000.3.11f1"), package);
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        const QString finished = cache.filePath(QStringLiteral("unity-player/6000.3.11f1/UnitySetup-Linux-Mono-Support-for-Editor-6000.3.11f1.pkg"));
        EnsureOptions options = unity.options;
        options.checkpoint = [&](QStringView point) -> Status {
            if (point == u"player-downloaded") {
                const QString other = cache.filePath(QStringLiteral("other.pkg"));
                if (!writeFile(other, playerPackage(playerItems("B"))) || ::rename(QFile::encodeName(other).constData(), QFile::encodeName(finished).constData()) != 0)
                    return makeError(ErrorKind::Io, QStringLiteral("cannot replace the package"));
            }
            return {};
        };
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), options);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        for (std::size_t i = 0; i < playerFiles.size(); ++i)
            QCOMPARE(readFile(game.filePath(QLatin1String(playerFiles[i].target))), playerContent("A", int(i)));
        // And when the verified package was already in the cache.
        QVERIFY(QFile::remove(game.filePath(QLatin1String(playerMarkerName))));
        QVERIFY(writeFile(finished, package));
        const EnsureOutcome reused = ensurePlayer(game.path(), cache.path(), options);
        QVERIFY2(reused.ok(), qPrintable(reused.error.message));
        QVERIFY(reused.report->cacheReused);
        for (std::size_t i = 0; i < playerFiles.size(); ++i)
            QCOMPARE(readFile(game.filePath(QLatin1String(playerFiles[i].target))), playerContent("A", int(i)));
    }

    void theMarkerRefusesSizesThatAreNoFileSize_data()
    {
        QTest::addColumn<QByteArray>("size");
        QTest::newRow("fraction") << QByteArray("1.5");
        QTest::newRow("negative fraction") << QByteArray("-0.5");
        QTest::newRow("past qint64") << QByteArray("1e300");
        QTest::newRow("past exact doubles") << QByteArray("9007199254740993");
        QTest::newRow("a string") << QByteArray("\"12\"");
    }
    void theMarkerRefusesSizesThatAreNoFileSize()
    {
        // Review N5: the size of a file in the player's marker is a JSON
        // number read as a double; anything but a whole number from 0 to
        // 2^53 is a broken entry, never truncated or converted out of range.
        QFETCH(QByteArray, size);
        FakeUnity unity;
        unity.publish(QStringLiteral("6000.3.11f1"), playerPackage(playerItems("A")));
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        QVERIFY(ensurePlayer(game.path(), cache.path(), unity.options).ok());
        const QString markerPath = game.filePath(QLatin1String(playerMarkerName));
        QByteArray marker = readFile(markerPath);
        const auto installed = readPlayerMarker(game.path());
        QVERIFY(installed.ok());
        const QRegularExpression first(QStringLiteral("\"size\":\\s*%1\\b").arg(installed->files.front().size));
        const QRegularExpressionMatch found = first.match(QString::fromUtf8(marker));
        QVERIFY(found.hasMatch());
        marker.replace(found.capturedStart(), found.capturedLength(), "\"size\": " + size);
        QVERIFY(writeFile(markerPath, marker));
        const auto broken = readPlayerMarker(game.path());
        QVERIFY2(!broken.ok(), qPrintable(QStringLiteral("size %1 was read as %2").arg(QString::fromLatin1(size)).arg(broken.ok() ? broken->files.front().size : 0)));
        QCOMPARE(broken.error().kind, ErrorKind::Malformed);
    }

    void theCacheIsNeverEmptiedThroughALink()
    {
        // A link where the player's cache (or the
        // cache directory itself) should be is removed as a link; the
        // directory it names is not emptied, and no download goes there.
        FakeUnity unity;
        unity.publish(QStringLiteral("6000.3.11f1"), playerPackage(playerItems("A")));
        QTemporaryDir game, cache, elsewhere;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        QVERIFY(ensurePlayer(game.path(), cache.path(), unity.options).ok());
        QVERIFY(writeFile(elsewhere.filePath(QStringLiteral("6000.3.11f1/keep.pkg")), "keep me"));
        QVERIFY(QFile::link(elsewhere.path(), cache.filePath(QLatin1String(playerCacheDirName))));
        const EnsureOutcome again = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY2(again.ok(), qPrintable(again.error.message));
        QCOMPARE(again.report->action, EnsureAction::AlreadyInstalled);
        QVERIFY2(QFileInfo::exists(elsewhere.filePath(QStringLiteral("6000.3.11f1/keep.pkg"))), "the cache was emptied through a link");
        QVERIFY(!QFileInfo::exists(cache.filePath(QLatin1String(playerCacheDirName))));
        // The cache directory itself a link: the download refuses it.
        QTemporaryDir parent;
        const QString linked = parent.filePath(QStringLiteral("cache"));
        QVERIFY(QFile::link(elsewhere.path(), linked));
        QVERIFY(QFile::remove(game.filePath(QLatin1String(playerMarkerName))));
        const EnsureOutcome refused = ensurePlayer(game.path(), linked, unity.options);
        QVERIFY(!refused.ok());
        QVERIFY2(!QFileInfo::exists(elsewhere.filePath(QLatin1String(playerCacheDirName))), "the download went through the link");
        QVERIFY(QFileInfo::exists(elsewhere.filePath(QStringLiteral("6000.3.11f1/keep.pkg"))));
    }

    void ensureReportsNetworkFailures()
    {
        FakeUnity unity;
        unity.server.route(FakeUnity::apiPath(QStringLiteral("6000.3.11f1")), Script{404});
        QTemporaryDir game, cache;
        QVERIFY(writeGameVersion(game.path(), "6000.3.11f1"));
        EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!outcome.ok());
        QCOMPARE(outcome.network, net::NetError::NotFound);
        // An answer that names another release.
        unity.server.route(FakeUnity::apiPath(QStringLiteral("6000.3.11f1")),
                           Script{200, apiAnswer(QStringLiteral("6000.3.10f1"), QStringLiteral("http://127.0.0.1/x.pkg"), 10, md5Raw("x"))});
        outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!outcome.ok());
        QCOMPARE(outcome.error.kind, ErrorKind::NotFound);
        QCOMPARE(outcome.network, net::NetError::None);
        // An API answer larger than its cap.
        Script huge{200, QByteArray(5 << 20, ' ')};
        unity.server.route(FakeUnity::apiPath(QStringLiteral("6000.3.11f1")), huge);
        outcome = ensurePlayer(game.path(), cache.path(), unity.options);
        QVERIFY(!outcome.ok());
        QCOMPARE(outcome.network, net::NetError::TooLarge);
    }

    // --- AC3: the real package, opt-in --------------------------------------------------------

    void onlineRealPackage()
    {
        if (qEnvironmentVariable("TAVERN_UNITY_ONLINE") != u"1")
            QSKIP("talks to Unity's servers (81 MB); run tests/unity/run --online");
        const QString reference = sourcePath(QStringLiteral("reference"));
        const QString source = reference + QStringLiteral("/game/Bin/Hearthstone_Data/");
        QVERIFY2(QFileInfo::exists(source + QStringLiteral("globalgamemanagers")), "reference/game is needed");
        QTemporaryDir game, cache;
        QVERIFY(QDir().mkpath(game.filePath(QStringLiteral("Bin/Hearthstone_Data"))));
        for (const char *name : {"globalgamemanagers", "globalgamemanagers.assets", "resources.assets", "level0"})
            QVERIFY(QFile::copy(source + QLatin1String(name), game.filePath(QStringLiteral("Bin/Hearthstone_Data/") + QLatin1String(name))));

        EnsureOptions options;
        options.log = [](const QString &line) { qInfo("  ensurePlayer: %s", qPrintable(line)); };
        QElapsedTimer clock;
        clock.start();
        const EnsureOutcome outcome = ensurePlayer(game.path(), cache.path(), options);
        QVERIFY2(outcome.ok(), qPrintable(outcome.error.message));
        qInfo("installed in %lld ms: action %s, version %s, revision %s, %lld bytes downloaded from %s",
              clock.elapsed(), qPrintable(nameOf(outcome.report->action)), qPrintable(outcome.report->version),
              qPrintable(outcome.report->revision), outcome.report->bytesDownloaded,
              qPrintable(outcome.report->packageUrl.toString()));
        QCOMPARE(outcome.report->version, QStringLiteral("6000.3.11f1"));
        QCOMPARE(outcome.report->revision, QStringLiteral("3000ef702840"));
        QCOMPARE(outcome.report->bytesDownloaded, 81319771);

        // Byte for byte and mode for mode against the reference player, and
        // size and MD5 against the reference manifest of the working install.
        const QString player = reference + QStringLiteral("/unity-player/6000.3.11f1/");
        const QString referenceNames[] = {
            QStringLiteral("LinuxPlayer"),
            QStringLiteral("UnityPlayer.so"),
            QStringLiteral("Data/MonoBleedingEdge/etc/mono/config"),
            QStringLiteral("Data/MonoBleedingEdge/x86_64/libmonobdwgc-2.0.so"),
            QStringLiteral("Data/MonoBleedingEdge/x86_64/libmono-native.so"),
            QStringLiteral("Data/MonoBleedingEdge/x86_64/libMonoPosixHelper.so"),
        };
        QHash<QString, QPair<QString, qint64>> manifest;
        // The reference install's file list lives beside the recordings
        // (bin/reference-manifest; not part of the repository).
        const QString recordings = qEnvironmentVariableIsSet("TAVERN_RECORDINGS") ? qEnvironmentVariable("TAVERN_RECORDINGS")
                                                                                  : sourcePath(QStringLiteral("build/recordings"));
        const QByteArray list = readFile(recordings + QStringLiteral("/reference-manifest.tsv"));
        QVERIFY2(!list.isEmpty(), qPrintable(recordings + QStringLiteral("/reference-manifest.tsv is needed (bin/reference-manifest)")));
        for (const QByteArray &line : list.split('\n')) {
            const QList<QByteArray> fields = line.split('\t');
            if (fields.size() == 3)
                manifest.insert(QString::fromUtf8(fields[2]), {QString::fromLatin1(fields[0]), fields[1].toLongLong()});
        }
        for (std::size_t i = 0; i < playerFiles.size(); ++i) {
            const QString target = QLatin1String(playerFiles[i].target);
            const QString installed = game.filePath(target);
            const QString expected = player + referenceNames[i];
            const QByteArray ours = readFile(installed);
            const QByteArray theirs = readFile(expected);
            QVERIFY2(!theirs.isEmpty(), qPrintable(expected));
            const bool identical = ours == theirs;
            const QString md5 = QString::fromLatin1(md5Raw(ours).toHex());
            qInfo("%s %s %9lld mode %o (reference %o) %s %s", identical ? "IDENTICAL" : "DIFFERENT", qPrintable(md5),
                  qint64(ours.size()), modeOf(installed), modeOf(expected),
                  manifest.value(target).first == md5 && manifest.value(target).second == ours.size() ? "manifest-ok" : "MANIFEST-DIFFERS",
                  qPrintable(target));
            QVERIFY(identical);
            QCOMPARE(modeOf(installed), modeOf(expected));
            QCOMPARE(manifest.value(target).first, md5);
            QCOMPARE(manifest.value(target).second, qint64(ours.size()));
        }
        qInfo("game directory after install:\n    %s", qPrintable(treeOf(game.path()).join(QStringLiteral("\n    "))));
        qInfo("cache directory after install: %lld entries", qint64(treeOf(cache.path()).size()));
        QCOMPARE(treeOf(cache.path()), QStringList());

        clock.restart();
        const EnsureOutcome again = ensurePlayer(game.path(), cache.path(), options);
        QVERIFY(again.ok());
        qInfo("second call in %lld ms: %s", clock.elapsed(), qPrintable(nameOf(again.report->action)));
        QCOMPARE(again.report->action, EnsureAction::AlreadyInstalled);
    }
};

QTEST_GUILESS_MAIN(TestUnity)
#include "tst_unity.moc"
