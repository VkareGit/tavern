// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of Tavern updating itself (src/selfupdate), against the download
// tests' local server (tests/net/testserver.h) standing in for GitHub: its
// API answer, the release's SHA256SUMS and its AppImage. Nothing reaches
// the network.
//
// The "new Tavern" that installs itself is this test program: served with
// the AppImage marks written into its ELF header (bytes 8 to 10, which the
// kernel and the loader ignore), and run as `<file> self-install --json`
// it does what a real AppImage does: selfinstall::install with itself as
// the image, in the HOME and XDG directories it inherits (main() below).
// Each run leaves a line in $TAVERN_FAKE_IMAGE_RAN, so a test can show
// that a refused file was never run.
#include "releaseassets.h"
#include "selfinstall.h"
#include "testserver.h"
#include "updater.h"

#include "installlock.h"
#include "version.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>

using namespace tavern;
using namespace tavern::selfupdate;
using tavern::test::Script;
using tavern::test::TestServer;
namespace si = tavern::selfinstall;

namespace {

constexpr char noBus[] = "unix:path=/nonexistent/tavern-test-no-bus";
const QByteArray latestPath = "/repos/acc/repo/releases/latest";

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArray sha256(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

// Every file, link and directory below `root`, with a hash of each file's
// bytes, its mode and its time of last change, for before-and-after.
QMap<QString, QByteArray> treeOf(const QString &root)
{
    QMap<QString, QByteArray> tree;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info(path);
        const QString relative = QDir(root).relativeFilePath(path);
        if (info.isSymLink())
            tree.insert(relative, "link:" + QFile::encodeName(info.symLinkTarget()));
        else if (info.isDir())
            tree.insert(relative, "dir");
        else
            tree.insert(relative, sha256(readFile(path)).toHex() + ' ' + QByteArray::number(int(info.permissions()), 16) + ' '
                                      + QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
    }
    return tree;
}

// This program's bytes with the AppImage type 2 marks: the "new Tavern".
const QByteArray &imageBytes()
{
    static const QByteArray bytes = [] {
        QByteArray program = readFile(QCoreApplication::applicationFilePath());
        if (program.size() > 11)
            program.replace(8, 3, QByteArray("AI\x02", 3));
        return program;
    }();
    return bytes;
}

QByteArray sumsFor(const QList<QPair<QString, QByteArray>> &files)
{
    QByteArray text;
    for (const auto &[name, bytes] : files)
        text += sha256(bytes).toHex() + "  " + name.toUtf8() + '\n';
    return text;
}

// One throwaway home with a chosen Tavern folder, a game in it, a made-up
// login, settings and the release check's record: what an update must not
// touch.
struct World {
    QTemporaryDir dir;
    QString home;
    si::Places places;
    TestServer server;
    Origins origins;
    QString ran;

    World()
    {
        home = dir.path() + QStringLiteral("/home");
        places = si::Places::under(home);
        places.path = {places.commandDirectory()};
        QDir().mkpath(places.commandDirectory());
        qputenv("HOME", QFile::encodeName(home));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(places.configHome));
        qputenv("XDG_DATA_HOME", QFile::encodeName(places.dataHome));
        qputenv("XDG_STATE_HOME", QFile::encodeName(places.stateHome));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(places.cacheHome));
        qputenv("XDG_DATA_DIRS", QFile::encodeName(places.dataDirs.join(u':')));
        ran = dir.path() + QStringLiteral("/ran.log");
        qputenv("TAVERN_FAKE_IMAGE_RAN", QFile::encodeName(ran));
        qunsetenv("TAVERN_FAKE_IMAGE_FAIL");
        // What is the person's and not Tavern's to change.
        writeFile(places.configHome + QStringLiteral("/tavern/settings.json"),
                  QByteArray(R"({"format": 1, "tavernFolder": ")") + QFile::encodeName(gameFolder()) + "\"}\n");
        writeFile(gameFolder() + QStringLiteral("/Hearthstone/Hearthstone.app/Contents/Info.plist"), "<plist/>\n");
        writeFile(gameFolder() + QStringLiteral("/Hearthstone/.tavern-token-test"), "made-up login for the test\n");
        writeFile(gameFolder() + QStringLiteral("/store/data/00/00"), QByteArray(4096, 'x'));
        writeFile(places.stateHome + QStringLiteral("/tavern/release-check.json"), R"({"format": 1, "latest": "0.1.3"})");
        QVERIFY(server.listen());
        origins.project = releasecheck::ProjectAddress{QUrl(server.base().toString() + QStringLiteral("/acc/repo")), QStringLiteral("acc"),
                                                       QStringLiteral("repo")};
        origins.apiBase = server.base();
        origins.storageHosts = {QStringLiteral("storage.test")};
        origins.loopbackHttp = true;
    }

    QString gameFolder() const { return home + QStringLiteral("/Games/Tavern"); }

    // The person's things: the Tavern folder, the settings and the state
    // Tavern keeps besides its own install record.
    QMap<QString, QByteArray> personal() const
    {
        QMap<QString, QByteArray> tree;
        for (const QString &root : {gameFolder(), places.configHome})
            for (auto [key, value] : treeOf(root).asKeyValueRange())
                tree.insert(root + u'/' + key, value);
        tree.insert(QStringLiteral("release-check"), readFile(places.stateHome + QStringLiteral("/tavern/release-check.json")));
        return tree;
    }

    QByteArray release(const QString &tag, const QList<QJsonObject> &assets, bool draft = false, bool prerelease = false) const
    {
        QJsonArray list;
        for (const QJsonObject &asset : assets)
            list.append(asset);
        return QJsonDocument(QJsonObject{{"tag_name", tag},
                                         {"draft", draft},
                                         {"prerelease", prerelease},
                                         {"html_url", origins.project.page.toString() + QStringLiteral("/releases/tag/") + tag},
                                         {"assets", list}})
            .toJson();
    }
    QJsonObject asset(const QString &tag, const QString &name, qint64 size, const QString &url = {}) const
    {
        return QJsonObject{{"name", name},
                           {"size", double(size)},
                           {"content_type", "application/octet-stream"},
                           {"browser_download_url",
                            url.isEmpty() ? origins.project.page.toString() + QStringLiteral("/releases/download/") + tag + u'/' + name : url}};
    }
    static QByteArray path(const QString &tag, const QString &name) { return "/acc/repo/releases/download/" + tag.toUtf8() + '/' + name.toUtf8(); }

    // A release of `version` with this image and its own SHA256SUMS
    // (or the one given).
    void publish(const QString &version, const QByteArray &image, std::optional<QByteArray> sums = std::nullopt)
    {
        const QString tag = u'v' + version;
        const QString name = QStringLiteral("Tavern-%1-x86_64.AppImage").arg(version);
        const QByteArray sumsText = sums.value_or(sumsFor({{name, image}, {QStringLiteral("tavern-%1-1-x86_64.pkg.tar.zst").arg(version), "pkg"}}));
        server.route(latestPath, Script{200, release(tag, {asset(tag, name, image.size()), asset(tag, QStringLiteral("SHA256SUMS"), sumsText.size())})});
        server.route(path(tag, QStringLiteral("SHA256SUMS")), Script{200, sumsText});
        server.route(path(tag, name), Script{200, image});
    }

    // The installed copy of an older Tavern, installed as a real AppImage
    // installs itself, and this Tavern running from it.
    si::Running installOld(const QString &version)
    {
        const QString downloaded = dir.path() + QStringLiteral("/Downloads/Tavern-old.AppImage");
        QByteArray old("\x7f" "ELF\x02\x01\x01\x00" "AI\x02", 11);
        old += QByteArray(4000, 'o');
        writeFile(downloaded, old);
        QFile::setPermissions(downloaded, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        si::Running first;
        first.image = QFileInfo(downloaded).canonicalFilePath();
        first.version = version;
        si::Options quiet;
        quiet.refreshCaches = false;
        const si::Outcome installed = si::install(places, first, quiet);
        if (!installed.ok)
            qWarning("installing the old copy failed: %s", qPrintable(installed.error));
        si::Running running;
        running.image = places.copyPath();
        running.version = version;
        running.program = running.image;
        return running;
    }

    UpdateSettings settings(const si::Running &running) const
    {
        UpdateSettings s;
        s.origins = origins;
        s.places = places;
        s.running = running;
        s.network.retries = 1;
        s.network.retryDelay = std::chrono::milliseconds(20);
        s.network.maxRetryDelay = std::chrono::milliseconds(20);
        s.installTimeout = std::chrono::milliseconds(60'000);
        return s;
    }

    QString workDirectory() const { return places.cacheHome + QStringLiteral("/tavern/self-update"); }
    QStringList workFiles() const { return QDir(workDirectory()).entryList(QDir::Files | QDir::Hidden | QDir::System); }
    bool imageRan() const { return QFileInfo::exists(ran); }
};

Outcome run(Updater &updater, int timeoutMs = 60'000)
{
    QSignalSpy spy(&updater, &Updater::finished);
    updater.start();
    if (!spy.wait(timeoutMs))
        return Outcome{};
    return spy.first().first().value<Outcome>();
}

Outcome run(const UpdateSettings &settings, int timeoutMs = 60'000)
{
    Updater updater(settings);
    return run(updater, timeoutMs);
}

} // namespace

class SelfUpdateTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        qRegisterMetaType<Outcome>();
        qRegisterMetaType<Step>();
        qputenv("DBUS_SESSION_BUS_ADDRESS", noBus);
        qunsetenv("DISPLAY");
        QVERIFY(looksLikeAppImage(imageBytes()));
    }

    // Which addresses an update may ask, and which it never asks.
    void addresses_data()
    {
        QTest::addColumn<QString>("url");
        QTest::addColumn<bool>("loopback");
        QTest::addColumn<bool>("allowed");
        QTest::newRow("api") << "https://api.github.com/repos/VkareGit/tavern/releases/latest" << false << true;
        QTest::newRow("repository") << "https://github.com/VkareGit/tavern/releases/download/v0.1.3/SHA256SUMS" << false << true;
        QTest::newRow("measured storage") << "https://release-assets.githubusercontent.com/github-production-release-asset/1/x?sig=1" << false
                                          << true;
        QTest::newRow("older storage") << "https://objects.githubusercontent.com/x" << false << true;
        QTest::newRow("http to github") << "http://github.com/VkareGit/tavern/releases/download/v0.1.3/SHA256SUMS" << false << false;
        QTest::newRow("http to storage") << "http://release-assets.githubusercontent.com/x" << false << false;
        QTest::newRow("look-alike") << "https://githubusercontent.com.example.org/x" << false << false;
        QTest::newRow("suffix without dot") << "https://evilgithubusercontent.com/x" << false << false;
        QTest::newRow("other host") << "https://example.org/VkareGit/tavern/releases/download/v0.1.3/x" << false << false;
        QTest::newRow("user info") << "https://user:secret@github.com/VkareGit/tavern" << false << false;
        QTest::newRow("loopback refused") << "http://127.0.0.1:8080/x" << false << false;
        QTest::newRow("loopback for tests") << "http://127.0.0.1:8080/x" << true << false;
        QTest::newRow("ftp") << "ftp://github.com/x" << false << false;
    }
    void addresses()
    {
        QFETCH(QString, url);
        QFETCH(bool, loopback);
        QFETCH(bool, allowed);
        Origins origins;
        origins.loopbackHttp = loopback;
        QCOMPARE(addressAllowed(QUrl(url), origins), allowed);
        // Even for the tests, a loopback address passes only as the API's
        // (or the repository's) own host.
        if (loopback) {
            origins.apiBase = QUrl(QStringLiteral("http://127.0.0.1:8080"));
            QVERIFY(addressAllowed(QUrl(url), origins));
        }
    }

    void releaseFiles()
    {
        Origins origins;
        const auto answer = [](const QString &tag, const QJsonArray &assets, bool draft = false) {
            return QJsonDocument(QJsonObject{{"tag_name", tag}, {"draft", draft}, {"prerelease", false}, {"assets", assets}}).toJson();
        };
        const auto asset = [](const QString &name, double size, const QString &url) {
            return QJsonObject{{"name", name}, {"size", size}, {"browser_download_url", url}};
        };
        const QString base = QStringLiteral("https://github.com/VkareGit/tavern/releases/download/v0.1.3/");
        const QJsonArray good{asset("Tavern-0.1.3-x86_64.AppImage", 158620152, base + "Tavern-0.1.3-x86_64.AppImage"),
                              asset("SHA256SUMS", 195, base + "SHA256SUMS"),
                              asset("tavern-0.1.3-1-x86_64.pkg.tar.zst", 6207760, base + "tavern-0.1.3-1-x86_64.pkg.tar.zst")};
        const auto files = parseLatestFiles(answer("v0.1.3", good), origins);
        QVERIFY(files);
        QVERIFY(files->files);
        QCOMPARE(files->files->image.size, 158620152);
        QCOMPARE(files->files->image.url.toString(), base + "Tavern-0.1.3-x86_64.AppImage");
        QCOMPARE(files->files->sums.url.toString(), base + "SHA256SUMS");
        QCOMPARE(files->files->page.toString(), QString("https://github.com/VkareGit/tavern/releases/tag/v0.1.3"));

        // A draft or a pre-release is not offered at all.
        const auto draft = parseLatestFiles(answer("v0.1.3", good, true), origins);
        QVERIFY(draft && !draft->files && draft->notOffered.contains("draft"));
        // Another account's file, another host, another tag's folder, a
        // query: refused, whatever the name says.
        for (const QString &url : {QStringLiteral("https://github.com/someone/tavern/releases/download/v0.1.3/Tavern-0.1.3-x86_64.AppImage"),
                                   QStringLiteral("https://example.org/VkareGit/tavern/releases/download/v0.1.3/Tavern-0.1.3-x86_64.AppImage"),
                                   QStringLiteral("https://github.com/VkareGit/tavern/releases/download/v0.1.0/Tavern-0.1.3-x86_64.AppImage"),
                                   QStringLiteral("http://github.com/VkareGit/tavern/releases/download/v0.1.3/Tavern-0.1.3-x86_64.AppImage"),
                                   QStringLiteral("https://github.com/VkareGit/tavern/releases/download/v0.1.3/Tavern-0.1.3-x86_64.AppImage?x=1")}) {
            QJsonArray assets = good;
            assets[0] = asset("Tavern-0.1.3-x86_64.AppImage", 158620152, url);
            const auto refused = parseLatestFiles(answer("v0.1.3", assets), origins);
            QVERIFY2(!refused, qPrintable(url));
            QCOMPARE(refused.error().kind, ErrorKind::Malformed);
            QVERIFY(refused.error().message.contains("address"));
        }
        // Missing, twice, too large, a size that is no size.
        QVERIFY(!parseLatestFiles(answer("v0.1.3", QJsonArray{good[1]}), origins));
        QCOMPARE(parseLatestFiles(answer("v0.1.3", QJsonArray{good[1]}), origins).error().kind, ErrorKind::NotFound);
        QCOMPARE(parseLatestFiles(answer("v0.1.3", QJsonArray{good[0], good[0], good[1]}), origins).error().kind, ErrorKind::Ambiguous);
        QCOMPARE(parseLatestFiles(answer("v0.1.3", QJsonArray{asset("Tavern-0.1.3-x86_64.AppImage", double(maxImageBytes) + 1,
                                                                    base + "Tavern-0.1.3-x86_64.AppImage"),
                                                              good[1]}),
                                  origins)
                     .error()
                     .kind,
                 ErrorKind::TooLarge);
        QCOMPARE(parseLatestFiles(answer("v0.1.3", QJsonArray{asset("Tavern-0.1.3-x86_64.AppImage", 1.5, base + "Tavern-0.1.3-x86_64.AppImage"),
                                                              good[1]}),
                                  origins)
                     .error()
                     .kind,
                 ErrorKind::Malformed);
    }

    void sums()
    {
        const QByteArray digest = sha256("image");
        const QByteArray line = digest.toHex() + "  Tavern-0.1.3-x86_64.AppImage\n";
        QCOMPARE(*sumFor(line, "Tavern-0.1.3-x86_64.AppImage"), digest);
        // sha256sum's binary mode and a Windows line end.
        QCOMPARE(*sumFor(digest.toHex() + " *Tavern-0.1.3-x86_64.AppImage\r\n", "Tavern-0.1.3-x86_64.AppImage"), digest);
        // Exactly that name: not a longer one, not a shorter one.
        QCOMPARE(sumFor(digest.toHex() + "  Tavern-0.1.3-x86_64.AppImage.zsync\n", "Tavern-0.1.3-x86_64.AppImage").error().kind,
                 ErrorKind::NotFound);
        QCOMPARE(sumFor(digest.toHex() + "  x/Tavern-0.1.3-x86_64.AppImage\n", "Tavern-0.1.3-x86_64.AppImage").error().kind,
                 ErrorKind::NotFound);
        QCOMPARE(sumFor(line + line, "Tavern-0.1.3-x86_64.AppImage").error().kind, ErrorKind::Ambiguous);
        QByteArray bad = line;
        bad[3] = 'g';
        QCOMPARE(sumFor(bad, "Tavern-0.1.3-x86_64.AppImage").error().kind, ErrorKind::Malformed);
        QCOMPARE(sumFor("", "Tavern-0.1.3-x86_64.AppImage").error().kind, ErrorKind::NotFound);
        QVERIFY(!looksLikeAppImage("\x7f" "ELF\x02\x01\x01\x00\x00\x00\x00"));
        QVERIFY(!looksLikeAppImage("#!/bin/sh\necho hi\n"));
    }

    // The whole way: the installed copy is replaced by the release's file,
    // which installed itself; the game, the login, the settings and the
    // release check's record are as they were, and nothing is left in the
    // work directory.
    void updatesTheInstalledCopy()
    {
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        QVERIFY(QFileInfo::exists(world.places.copyPath()));
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        qputenv("TAVERN_FAKE_IMAGE_VERSION", "0.1.3");
        const auto before = world.personal();

        Updater updater(world.settings(running));
        QList<Step> steps;
        connect(&updater, &Updater::stepChanged, this, [&](Step step) { steps << step; });
        qint64 lastDone = -1;
        qint64 lastTotal = -1;
        connect(&updater, &Updater::progress, this, [&](qint64 done, qint64 total, qint64) {
            QVERIFY(done >= lastDone);
            lastDone = done;
            lastTotal = total;
        });
        const Outcome outcome = run(updater);
        QVERIFY2(outcome.end == Outcome::End::Updated, qPrintable(outcome.sentence + " " + outcome.detail));
        QCOMPARE(outcome.mode, Mode::Replace);
        QCOMPARE(outcome.from, QString("0.1.2"));
        QCOMPARE(outcome.to, QString("0.1.3"));
        QCOMPARE(outcome.program, world.places.copyPath());
        QCOMPARE(steps, (QList<Step>{Step::Checking, Step::Downloading, Step::Verifying, Step::Installing}));
        QCOMPARE(lastDone, imageBytes().size());
        QCOMPARE(lastTotal, imageBytes().size());
        // The copy is the release's file, recorded as that version.
        QCOMPARE(sha256(readFile(world.places.copyPath())), sha256(imageBytes()));
        const si::Status status = si::inspect(world.places, running);
        QCOMPARE(status.copy, si::Status::Copy::Installed);
        QCOMPARE(status.copyVersion, QString("0.1.3"));
        QVERIFY(world.imageRan());
        QCOMPARE(world.workFiles(), QStringList());
        QCOMPARE(world.personal(), before);
        // One request each: the answer, the sums, the file.
        QCOMPARE(world.server.hitCount(latestPath), 1);
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", "SHA256SUMS")), 1);
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", "Tavern-0.1.3-x86_64.AppImage")), 1);
    }

    // A file whose SHA-256 is not the release's, a release whose SHA256SUMS
    // has no line for it, a file that is not an AppImage: nothing runs,
    // nothing is replaced, nothing stays in the work directory.
    void refusedFilesChangeNothing_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("kind");
        QTest::newRow("checksum differs") << "checksum" << "checksum";
        QTest::newRow("no line for the file") << "no-line" << "checksum";
        QTest::newRow("not an AppImage") << "not-appimage" << "not-appimage";
        QTest::newRow("shorter than the release says") << "short" << "network";
        QTest::newRow("cut off half way") << "cut" << "network";
    }
    void refusedFilesChangeNothing()
    {
        QFETCH(QString, how);
        QFETCH(QString, kind);
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        const QByteArray copyBefore = readFile(world.places.copyPath());
        const auto homeBefore = treeOf(world.home);
        const QString name = QStringLiteral("Tavern-0.1.3-x86_64.AppImage");
        if (how == u"checksum") {
            QByteArray other = imageBytes();
            other[other.size() / 2] = char(other.at(other.size() / 2) ^ 1);
            world.publish(QStringLiteral("0.1.3"), imageBytes(), sumsFor({{name, other}}));
        } else if (how == u"no-line") {
            world.publish(QStringLiteral("0.1.3"), imageBytes(), sumsFor({{QStringLiteral("tavern-0.1.3-1-x86_64.pkg.tar.zst"), "pkg"}}));
        } else if (how == u"not-appimage") {
            QByteArray script = "#!/bin/sh\ntouch \"$TAVERN_FAKE_IMAGE_RAN\"\n";
            script += QByteArray(5000, '#');
            world.publish(QStringLiteral("0.1.3"), script);
        } else {
            world.publish(QStringLiteral("0.1.3"), imageBytes());
            Script broken{200, imageBytes()};
            if (how == u"short")
                broken.body = imageBytes().left(imageBytes().size() - 100);
            else
                broken.sendBytes = imageBytes().size() / 2;
            world.server.route(World::path("v0.1.3", name), broken);
        }
        UpdateSettings settings = world.settings(running);
        settings.network.retries = 0;
        settings.network.resumeMinBytes = 0;
        const Outcome outcome = run(settings);
        QCOMPARE(outcome.end, Outcome::End::Failed);
        QCOMPARE(outcome.kind, kind);
        QVERIFY(outcome.sentence.contains("not changed"));
        QVERIFY(!world.imageRan());
        QCOMPARE(readFile(world.places.copyPath()), copyBefore);
        QCOMPARE(world.workFiles(), QStringList());
        // The home is as it was but for the (now empty) work directory.
        auto homeAfter = treeOf(world.home);
        for (const QString &key : homeAfter.keys())
            if (key.startsWith(QLatin1String(".cache")))
                homeAfter.remove(key);
        QCOMPARE(homeAfter, homeBefore);
    }

    // An address outside the repository, a redirect to a host that is not
    // the measured one, a file larger than the limit: refused before any
    // byte of it is fetched from there.
    void foreignAddressesAreNotAsked()
    {
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        const QString name = QStringLiteral("Tavern-0.1.3-x86_64.AppImage");
        const QByteArray sumsText = sumsFor({{name, imageBytes()}});
        // Another repository's file named in the answer.
        world.server.route(latestPath,
                           Script{200, world.release("v0.1.3", {world.asset("v0.1.3", name, imageBytes().size(),
                                                                            world.server.base().toString() + "/other/repo/releases/download/v0.1.3/" + name),
                                                                world.asset("v0.1.3", "SHA256SUMS", sumsText.size())})});
        Outcome outcome = run(world.settings(running));
        QCOMPARE(outcome.end, Outcome::End::Failed);
        QCOMPARE(outcome.kind, QString("address"));
        QCOMPARE(world.server.hitCount("/other/repo/releases/download/v0.1.3/" + name.toUtf8()), 0);
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", name)), 0);

        // A redirect off the allowed hosts is not followed.
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        Script away{302, {}};
        away.headers = {{"Location", QStringLiteral("http://evil.localhost:%1/x").arg(world.server.base().port()).toUtf8()}};
        world.server.route(World::path("v0.1.3", name), away);
        outcome = run(world.settings(running));
        QCOMPARE(outcome.end, Outcome::End::Failed);
        QCOMPARE(outcome.kind, QString("address"));
        QVERIFY(outcome.detail.contains("evil.localhost"));
        QVERIFY(!world.imageRan());

        // A file larger than the limit is not downloaded at all.
        world.server.route(latestPath, Script{200, world.release("v0.1.3", {world.asset("v0.1.3", name, maxImageBytes + 1),
                                                                            world.asset("v0.1.3", "SHA256SUMS", sumsText.size())})});
        const int hits = world.server.hitCount(World::path("v0.1.3", name));
        outcome = run(world.settings(running));
        QCOMPARE(outcome.kind, QString("too-large"));
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", name)), hits);
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", "SHA256SUMS")), 1);
        QCOMPARE(world.workFiles(), QStringList());
    }

    // GitHub answers a download with a redirect to its storage: one to an
    // allowed address is followed (here another port of this machine; the
    // storage hosts' rule itself is checked in addresses()).
    void followsAnAllowedRedirect()
    {
        World world;
        TestServer storage;
        QVERIFY(storage.listen());
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        qputenv("TAVERN_FAKE_IMAGE_VERSION", "0.1.3");
        storage.route("/stored/image", Script{200, imageBytes()});
        Script moved{302, {}};
        moved.headers = {{"Location", storage.base().toString().toUtf8() + "/stored/image"}};
        world.server.route(World::path("v0.1.3", "Tavern-0.1.3-x86_64.AppImage"), moved);
        const Outcome outcome = run(world.settings(running));
        QVERIFY2(outcome.end == Outcome::End::Updated, qPrintable(outcome.sentence + " " + outcome.detail));
        QCOMPARE(storage.hitCount("/stored/image"), 1);
        QCOMPARE(sha256(readFile(world.places.copyPath())), sha256(imageBytes()));
    }

    // Never back, never the same version again, never a draft or a
    // pre-release: nothing is downloaded.
    void neverDowngradesOrRepeats_data()
    {
        QTest::addColumn<QString>("tag");
        QTest::addColumn<bool>("draft");
        QTest::addColumn<bool>("prerelease");
        QTest::addColumn<QString>("copyVersion");
        QTest::newRow("same") << "v0.1.2" << false << false << "0.1.2";
        QTest::newRow("older") << "v0.1.1" << false << false << "0.1.2";
        QTest::newRow("draft") << "v0.1.3" << true << false << "0.1.2";
        QTest::newRow("pre-release") << "v0.1.3" << false << true << "0.1.2";
        QTest::newRow("pre-release tag") << "v0.1.3-rc.1" << false << false << "0.1.2";
        QTest::newRow("installed copy already newer") << "v0.1.3" << false << false << "0.1.3";
    }
    void neverDowngradesOrRepeats()
    {
        QFETCH(QString, tag);
        QFETCH(bool, draft);
        QFETCH(bool, prerelease);
        QFETCH(QString, copyVersion);
        World world;
        si::Running running = world.installOld(copyVersion);
        // A file of 0.1.2 run while the copy is installed.
        running.image = world.dir.path() + QStringLiteral("/Downloads/Tavern-old.AppImage");
        running.version = QStringLiteral("0.1.2");
        const QString name = QStringLiteral("Tavern-0.1.3-x86_64.AppImage");
        const QByteArray sumsText = sumsFor({{name, imageBytes()}});
        world.server.route(latestPath, Script{200, world.release(tag, {world.asset(tag, name, imageBytes().size()),
                                                                       world.asset(tag, "SHA256SUMS", sumsText.size())},
                                                                 draft, prerelease)});
        const Outcome outcome = run(world.settings(running));
        QVERIFY2(outcome.end == Outcome::End::UpToDate, qPrintable(nameOf(outcome.end) + " " + outcome.detail));
        QCOMPARE(world.server.hitCount("/acc/repo/releases/download/" + tag.toUtf8() + "/SHA256SUMS"), 0);
        QCOMPARE(world.server.hitCount("/acc/repo/releases/download/" + tag.toUtf8() + '/' + name.toUtf8()), 0);
        QVERIFY(!world.imageRan());
    }

    // Cancelled half way: the copy is as it was and the partial file is
    // gone; the next try starts over and succeeds.
    void cancelledThenAgain()
    {
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        const QByteArray copyBefore = readFile(world.places.copyPath());
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        Script slow{200, imageBytes()};
        slow.burstBytes = 256 * 1024;
        slow.trickleBytes = 64 * 1024;
        slow.trickleIntervalMs = 50;
        world.server.route(World::path("v0.1.3", "Tavern-0.1.3-x86_64.AppImage"), QList<Script>{slow, Script{200, imageBytes()}});
        qputenv("TAVERN_FAKE_IMAGE_VERSION", "0.1.3");
        {
            Updater updater(world.settings(running));
            QSignalSpy finished(&updater, &Updater::finished);
            bool cancelled = false;
            bool sawPart = false;
            connect(&updater, &Updater::progress, this, [&](qint64 done, qint64, qint64) {
                if (done > 0 && !cancelled) {
                    sawPart = world.workFiles() == QStringList{QStringLiteral("Tavern-0.1.3-x86_64.AppImage.part")};
                    cancelled = updater.cancel();
                }
            });
            updater.start();
            QVERIFY(finished.wait(30'000));
            const Outcome outcome = finished.first().first().value<Outcome>();
            QCOMPARE(outcome.end, Outcome::End::Cancelled);
            QVERIFY(sawPart);
            QVERIFY(!world.imageRan());
            QCOMPARE(readFile(world.places.copyPath()), copyBefore);
            QCOMPARE(world.workFiles(), QStringList());
        }
        const Outcome again = run(world.settings(running));
        QVERIFY2(again.end == Outcome::End::Updated, qPrintable(again.detail));
        QCOMPARE(sha256(readFile(world.places.copyPath())), sha256(imageBytes()));
    }

    // The network gone (nothing answers at the download address), and an
    // earlier update killed half way: the copy stays, and what the killed
    // one left is cleared.
    void networkGoneAndLeftovers()
    {
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        const QByteArray copyBefore = readFile(world.places.copyPath());
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        writeFile(world.workDirectory() + QStringLiteral("/Tavern-0.1.3-x86_64.AppImage.part"), "left by a killed update");
        UpdateSettings settings = world.settings(running);
        settings.network.retries = 0;
        settings.network.connectTimeout = std::chrono::milliseconds(2000);
        // A port nothing listens on.
        int port = 0;
        {
            TestServer gone;
            QVERIFY(gone.listen());
            port = gone.base().port();
        }
        settings.origins.project.page.setPort(port);
        world.server.route(latestPath, Script{200, world.release(
                                                       "v0.1.3", {world.asset("v0.1.3", "Tavern-0.1.3-x86_64.AppImage", imageBytes().size(),
                                                                              QStringLiteral("http://127.0.0.1:%1/acc/repo/releases/download/v0.1.3/Tavern-0.1.3-x86_64.AppImage").arg(port)),
                                                                  world.asset("v0.1.3", "SHA256SUMS", 100,
                                                                              QStringLiteral("http://127.0.0.1:%1/acc/repo/releases/download/v0.1.3/SHA256SUMS").arg(port))})});
        const Outcome outcome = run(settings);
        QCOMPARE(outcome.end, Outcome::End::Failed);
        QCOMPARE(outcome.kind, QString("network"));
        QCOMPARE(outcome.sentence, QString("The download did not finish; this Tavern was not changed and keeps working."));
        QCOMPARE(readFile(world.places.copyPath()), copyBefore);
        QCOMPARE(world.workFiles(), QStringList());
    }

    // The new Tavern's own install fails: this one keeps working, the file
    // is not left behind.
    void failedInstallKeepsThisOne()
    {
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        const QByteArray copyBefore = readFile(world.places.copyPath());
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        qputenv("TAVERN_FAKE_IMAGE_FAIL", "1");
        const Outcome outcome = run(world.settings(running));
        qunsetenv("TAVERN_FAKE_IMAGE_FAIL");
        QCOMPARE(outcome.end, Outcome::End::Failed);
        QCOMPARE(outcome.kind, QString("install"));
        QVERIFY(outcome.detail.contains("pretends to fail"));
        QVERIFY(world.imageRan());
        QCOMPARE(readFile(world.places.copyPath()), copyBefore);
        QCOMPARE(world.workFiles(), QStringList());
    }

    // A file run without installing: the new one goes next to it, the old
    // one stays, nothing is installed.
    void besideTheRunningFile()
    {
        World world;
        const QString downloads = world.dir.path() + QStringLiteral("/Downloads");
        const QString old = downloads + QStringLiteral("/Tavern-0.1.2-x86_64.AppImage");
        QByteArray oldBytes("\x7f" "ELF\x02\x01\x01\x00" "AI\x02", 11);
        oldBytes += QByteArray(4000, 'o');
        writeFile(old, oldBytes);
        si::Running running;
        running.image = QFileInfo(old).canonicalFilePath();
        running.version = QStringLiteral("0.1.2");
        running.program = running.image;
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        const Outcome outcome = run(world.settings(running));
        QVERIFY2(outcome.end == Outcome::End::Updated, qPrintable(outcome.detail));
        QCOMPARE(outcome.mode, Mode::Beside);
        const QString placed = QFileInfo(downloads + QStringLiteral("/Tavern-0.1.3-x86_64.AppImage")).absoluteFilePath();
        QCOMPARE(QFileInfo(outcome.program).canonicalFilePath(), QFileInfo(placed).canonicalFilePath());
        QCOMPARE(sha256(readFile(placed)), sha256(imageBytes()));
        QVERIFY(QFileInfo(placed).isExecutable());
        QCOMPARE(readFile(old), oldBytes);
        QVERIFY(!world.imageRan());
        QVERIFY(!QFileInfo::exists(world.places.copyPath()));
        QCOMPARE(world.workFiles(), QStringList());
        // A file of that name that is not the release's is never replaced.
        writeFile(placed, "someone else's file");
        const Outcome again = run(world.settings(running));
        QCOMPARE(again.kind, QString("io"));
        QCOMPARE(readFile(placed), QByteArray("someone else's file"));
    }

    // A package and a build of the sources say what to do and download
    // nothing.
    void packageAndSourceDownloadNothing()
    {
        World world;
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        si::Running running;
        running.version = QStringLiteral("0.1.2");
        running.program = QStringLiteral("/usr/lib/tavern/tavern");
        Outcome outcome = run(world.settings(running));
        QCOMPARE(outcome.end, Outcome::End::Manual);
        QCOMPARE(outcome.mode, Mode::Package);
        QVERIFY(outcome.sentence.contains("package manager"));
        QCOMPARE(outcome.page.toString(), world.origins.project.page.toString() + "/releases/tag/v0.1.3");
        running.program = world.dir.path() + QStringLiteral("/build/tavern");
        outcome = run(world.settings(running));
        QCOMPARE(outcome.end, Outcome::End::Manual);
        QCOMPARE(outcome.mode, Mode::Source);
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", "SHA256SUMS")), 0);
        QCOMPARE(world.server.hitCount(World::path("v0.1.3", "Tavern-0.1.3-x86_64.AppImage")), 0);
    }

    // While the game runs or is installed: refused with one sentence, and
    // nothing is asked.
    void waitsForTheGame()
    {
        World world;
        const si::Running running = world.installOld(QStringLiteral("0.1.2"));
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        UpdateSettings settings = world.settings(running);
        settings.busy = [] { return QStringLiteral("the game is running"); };
        Outcome outcome = run(settings);
        QCOMPARE(outcome.kind, QString("busy"));
        QCOMPARE(outcome.sentence,
                 QString("Tavern can update itself once the game is closed and no download or check of the game is running."));
        QCOMPARE(world.server.hitCount(latestPath), 0);

        // Another Tavern holds the game directory's lock.
        const QString game = world.gameFolder() + QStringLiteral("/Hearthstone");
        auto held = launch::InstallLock::acquire(game, launch::LockPurpose::Install, QStringLiteral("tavern install"));
        QVERIFY(held);
        settings.busy = {};
        settings.gameDirectory = game;
        outcome = run(settings);
        QCOMPARE(outcome.kind, QString("busy"));
        QCOMPARE(world.server.hitCount(latestPath), 0);
    }

    // The command: a build of the sources is told to build the new version
    // (status 3), the newest is status 0, a wrong option status 1.
    void command()
    {
        World world;
        world.publish(QStringLiteral("0.1.3"), imageBytes());
        const QString version = QString::fromLatin1(tavern::version);
        const QString base = world.server.base().toString();
        const auto tavern = [&](const QStringList &arguments, QByteArray *out, QByteArray *err) {
            // The server answers on this thread: wait with its loop turning.
            QProcess process;
            QSignalSpy done(&process, &QProcess::finished);
            process.start(QStringLiteral(TAVERN_BINARY), arguments);
            done.wait(60'000);
            *out = process.readAllStandardOutput();
            *err = process.readAllStandardError();
            return process.exitCode();
        };
        QByteArray out;
        QByteArray err;
        // A release newer than any version this program can have.
        world.publish(QStringLiteral("999.0.0"), imageBytes());
        int status = tavern({"self-update", "--json", "--api-url", base, "--repository-url", base + "/acc/repo"}, &out, &err);
        QVERIFY2(status == 3, err.constData());
        QJsonObject result = QJsonDocument::fromJson(out.split('\n').at(out.split('\n').size() - 2)).object();
        QCOMPARE(result.value("event").toString(), QString("result"));
        QCOMPARE(result.value("result").toString(), QString("manual"));
        QCOMPARE(result.value("mode").toString(), QString("source"));
        QCOMPARE(result.value("latest").toString(), QString("999.0.0"));
        QVERIFY(out.startsWith(R"({"event":"phase")"));

        world.publish(version, imageBytes());
        status = tavern({"self-update", "--api-url", base, "--repository-url", base + "/acc/repo"}, &out, &err);
        QCOMPARE(status, 0);
        QVERIFY(out.contains(QStringLiteral("Tavern %1 is the newest version.").arg(version).toUtf8()));

        status = tavern({"self-update", "--json", "--api-url", "http://example.org"}, &out, &err);
        QCOMPARE(status, 1);
        QCOMPARE(QJsonDocument::fromJson(err.trimmed()).object().value("kind").toString(), QString("usage"));
        QCOMPARE(world.server.hitCount(World::path("v999.0.0", "Tavern-999.0.0-x86_64.AppImage")), 0);
    }
};

// Run as `<file> self-install --json`: the new Tavern installing itself.
static int actAsImage()
{
    QCoreApplication::setApplicationName(QStringLiteral("tavern"));
    QFile ran(qEnvironmentVariable("TAVERN_FAKE_IMAGE_RAN"));
    if (ran.open(QIODevice::Append))
        ran.write(QByteArray("self-install APPIMAGE=") + qgetenv("APPIMAGE") + '\n');
    ran.close();
    if (qEnvironmentVariableIsSet("TAVERN_FAKE_IMAGE_FAIL")) {
        std::fprintf(stderr, "{\"error\":\"this image pretends to fail\",\"kind\":\"io\"}\n");
        return 1;
    }
    si::Running running;
    running.image = QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath();
    running.program = running.image;
    running.version = qEnvironmentVariable("TAVERN_FAKE_IMAGE_VERSION");
    si::Options options;
    options.refreshCaches = false;
    const si::Outcome outcome = si::install(si::Places::fromEnvironment(), running, options);
    if (!outcome.ok) {
        std::fprintf(stderr, "%s\n", QJsonDocument(QJsonObject{{"error", outcome.error}, {"kind", outcome.kind}}).toJson(QJsonDocument::Compact).constData());
        return 1;
    }
    std::printf("%s\n", QJsonDocument(outcome.toJson()).toJson(QJsonDocument::Compact).constData());
    return 0;
}

int main(int argc, char *argv[])
{
    if (argc >= 2 && qstrcmp(argv[1], "self-install") == 0) {
        QCoreApplication app(argc, argv);
        return actAsImage();
    }
    QCoreApplication app(argc, argv);
    SelfUpdateTest test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}

#include "tst_selfupdate.moc"
