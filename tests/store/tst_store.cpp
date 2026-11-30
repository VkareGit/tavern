// SPDX-License-Identifier: GPL-3.0-or-later
// The content store (src/engine/objectstore.h): nothing enters
// without its proof, writes are atomic, a process killed at any moment
// leaves either nothing or a complete object, and prune leaves only the
// metadata of the builds it is told to keep. The proofs are the keys a CDN
// serves objects by: the configs, BLTE objects and archive indexes of the
// synthetic build's recording (tests/synthetic), written in the layout of
// Blizzard's and checked against it by tests/generator. The store checks
// these proofs the same way for any build, so it needs no real bytes.

#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>
#include <QCryptographicHash>
#include <QScopeGuard>

#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "commandline.h"
#include "dirhandle.h"
#include "fixtures.h"
#include "md5.h"
#include "objectstore.h"
#include "tactconfig.h"

using namespace tavern;
using tavern::test::buildFile;
using tavern::test::buildFileByRole;
using tavern::test::buildFileOfRole;
using tavern::test::buildRecords;

namespace {

// Binds the result once: QVERIFY2 evaluates its message even on success.
#define VERIFY_OK(expression)                                                                                    \
    do {                                                                                                         \
        const auto &verifyOk = (expression);                                                                     \
        QVERIFY2(verifyOk.ok(), verifyOk.ok() ? "" : qPrintable(verifyOk.error().message));                     \
    } while (false)

// The synthetic build's recorded objects and the keys they are served by:
// both configs, the encoding table and install manifest, and its archive
// indexes (the first archive's and the selected ones).
struct Recorded {
    Md5 buildConfigKey{}, cdnConfigKey{}, encodingKey{}, installKey{};
    QByteArray buildConfig, cdnConfig, encoding, install;
    QStringList indexes;
    QString directory;
    QByteArray index(const QString &name) const { return buildFile(directory, name + QStringLiteral(".index")); }
};

const Recorded &recorded()
{
    static const Recorded made = [] {
        Recorded out;
        out.directory = tavern::test::standardRecording();
        const auto keyOf = [&](const char *role) { return *md5FromHex(buildFileOfRole(out.directory, QString::fromLatin1(role)).left(32)); };
        out.buildConfigKey = keyOf("build config");
        out.cdnConfigKey = keyOf("CDN config");
        out.encodingKey = keyOf("encoding table");
        out.installKey = keyOf("install manifest");
        out.buildConfig = buildFileByRole(out.directory, QStringLiteral("build config"));
        out.cdnConfig = buildFileByRole(out.directory, QStringLiteral("CDN config"));
        out.encoding = buildFileByRole(out.directory, QStringLiteral("encoding table"));
        out.install = buildFileByRole(out.directory, QStringLiteral("install manifest"));
        for (const QJsonObject &record : buildRecords(out.directory)) {
            const QString role = record.value(QLatin1String("role")).toString();
            const QString name = record.value(QLatin1String("file")).toString().left(32);
            if ((role == QLatin1String("archive index") || role == QLatin1String("selected archive index")) && !out.indexes.contains(name))
                out.indexes.append(name);
        }
        return out;
    }();
    return made;
}

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator generator(seed);
    for (char &byte : data)
        byte = char(generator.bounded(256));
    return data;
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

struct Run {
    int status = -1;
    QString out;
    QString err;
};

Run run(const QStringList &arguments)
{
    Run result;
    QTextStream out(&result.out);
    QTextStream err(&result.err);
    result.status = runCommandLine(arguments, out, err);
    out.flush();
    err.flush();
    return result;
}

} // namespace

class TestStore : public QObject {
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void contentAndConfigNeedTheirMd5();
    void blteObjectsAndIndexesNeedTheirProof();
    void streamingWriter();
    void writerLeavesNothingWhenDropped();
    void secondProcessIsRefused();
    void anEmptyLockFileIsNoLock();
    void crashMidWriteLeavesNothing();
    void killedAtRandomMoments();
    void pruneKeepsOnlyTheNamedBuild();
    void pruneWithoutKeepDropsOnlyContent();
    void pruneRefusesUnknownBuild();
    void verifyRemovesChangedObjects();
    void commandLine();
    // A directory that is not the store's, or reached through a link, is
    // never cleaned.
    void aForeignDirectoryIsLeftUntouched();
    void homeAndRootAreRefused();
    void aLinkInPlaceOfAnAreaIsRefused();
    void aMarkedStoreOpensAgain();
    void anEarlierStoreIsRecognised();
    void readOnlyOpeningWritesNothing();
    // Bind mounts, and what is no evidence of an earlier store.
    void aBindMountIsNeverCrossed_data();
    void aBindMountIsNeverCrossed();
    void aLockFileAloneIsNoEarlierStore();
    void anInterruptedFirstMarkingIsTakenUpAgain();
    void anEarlierFirstMarkingKilledBeforeItsAreasIsTakenUp();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString root() const { return m_dir->filePath(QStringLiteral("store")); }
};

void TestStore::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
}

void TestStore::cleanup()
{
    m_dir.reset();
}

void TestStore::contentAndConfigNeedTheirMd5()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    const QByteArray config = recorded().buildConfig;
    QVERIFY(!config.isEmpty());
    VERIFY_OK(store->put(StoreArea::Config, recorded().buildConfigKey, config));
    QVERIFY(store->contains(StoreArea::Config, recorded().buildConfigKey));
    QCOMPARE(*store->read(StoreArea::Config, recorded().buildConfigKey), config);
    // Again: already there, no second write.
    VERIFY_OK(store->put(StoreArea::Config, recorded().buildConfigKey, config));

    QByteArray changed = config;
    changed[0] = '!';
    const Status refused = store->put(StoreArea::Config, recorded().cdnConfigKey, changed);
    QVERIFY(!refused && refused.error().kind == ErrorKind::Mismatch);
    QVERIFY(!store->contains(StoreArea::Config, recorded().cdnConfigKey));

    const QByteArray content = randomBytes(10000, 1);
    VERIFY_OK(store->put(StoreArea::Content, md5Of(content), content));
    QVERIFY(QFileInfo::exists(root() + QStringLiteral("/content/") + toHex(md5Of(content)).left(2) + u'/' + toHex(md5Of(content))));
    QVERIFY(!store->put(StoreArea::Content, md5Of("other"), content));
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
}

void TestStore::blteObjectsAndIndexesNeedTheirProof()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    const QByteArray encoding = recorded().encoding;
    QVERIFY(!encoding.isEmpty());
    VERIFY_OK(store->put(StoreArea::Encoded, recorded().encodingKey, encoding));
    QVERIFY(store->contains(StoreArea::Encoded, recorded().encodingKey));
    // One byte of the last chunk changed: the header still matches the key,
    // the chunk's checksum does not.
    QByteArray changed = recorded().install;
    changed[changed.size() - 1] = static_cast<char>(changed.at(changed.size() - 1) ^ 1);
    const Status refused = store->put(StoreArea::Encoded, recorded().installKey, changed);
    QVERIFY2(!refused && refused.error().message.contains(QLatin1String("checksum")), refused ? "" : qPrintable(refused.error().message));
    QVERIFY(!store->contains(StoreArea::Encoded, recorded().installKey));

    for (const QString &name : recorded().indexes) {
        const QByteArray index = recorded().index(name);
        QVERIFY(!index.isEmpty());
        VERIFY_OK(store->put(StoreArea::Index, *md5FromHex(name), index));
        QVERIFY(QFileInfo::exists(root() + QStringLiteral("/index/") + name + QStringLiteral(".index")));
    }
    // An index under another archive's name, and one with a changed entry.
    const QByteArray first = recorded().index(recorded().indexes.at(0));
    QVERIFY(!store->put(StoreArea::Index, md5Of("not this archive"), first));
    QByteArray entry = first;
    entry[20] = static_cast<char>(entry.at(20) ^ 1);
    QVERIFY(!store->put(StoreArea::Index, md5Of("x"), entry));
    QCOMPARE(qsizetype(store->usage()->index.objects), recorded().indexes.size());
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
}

void TestStore::streamingWriter()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    const QByteArray content = randomBytes(3 * 1024 * 1024 + 17, 2);
    const Md5 key = md5Of(content);
    auto writer = store->beginContent(key, quint64(content.size()));
    VERIFY_OK(writer);
    for (qsizetype at = 0; at < content.size(); at += 65536)
        VERIFY_OK((*writer)->write(QByteArrayView(content).sliced(at, std::min<qsizetype>(65536, content.size() - at))));
    // Not visible before the commit.
    QVERIFY(!store->contains(StoreArea::Content, key));
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 1);
    VERIFY_OK((*writer)->commit());
    QVERIFY(store->contains(StoreArea::Content, key));
    QCOMPARE(*store->read(StoreArea::Content, key), content);
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);

    // Wrong bytes at the right length.
    QByteArray wrong = content;
    wrong[100] = static_cast<char>(wrong.at(100) ^ 1);
    auto other = store->beginContent(md5Of("other content"), quint64(wrong.size()));
    VERIFY_OK(other);
    VERIFY_OK((*other)->write(wrong));
    const Status refused = (*other)->commit();
    QVERIFY(!refused && refused.error().kind == ErrorKind::Mismatch);
    QVERIFY(!store->contains(StoreArea::Content, md5Of("other content")));
    // Longer than announced, and shorter.
    auto longer = store->beginContent(md5Of("abc"), 2);
    VERIFY_OK(longer);
    QVERIFY(!(*longer)->write("abc"));
    auto shorter = store->beginContent(md5Of("abc"), 4);
    VERIFY_OK(shorter);
    VERIFY_OK((*shorter)->write("abc"));
    QVERIFY(!(*shorter)->commit());
    QVERIFY(!store->contains(StoreArea::Content, md5Of("abc")));
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
}

void TestStore::writerLeavesNothingWhenDropped()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    {
        auto writer = store->beginContent(md5Of("dropped"), {});
        VERIFY_OK(writer);
        VERIFY_OK((*writer)->write("dropped"));
        QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 1);
    }
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
    QVERIFY(!store->contains(StoreArea::Content, md5Of("dropped")));
}

void TestStore::secondProcessIsRefused()
{
    // The lock also holds against other handles in the same process, and
    // names the owner.
    auto first = ObjectStore::open(root());
    VERIFY_OK(first);
    const auto second = ObjectStore::open(root());
    QVERIFY(!second);
    QVERIFY2(second.error().message.contains(QStringLiteral("in use by process %1").arg(::getpid())), qPrintable(second.error().message));
}

void TestStore::anEmptyLockFileIsNoLock()
{
    // What a process killed while taking the lock leaves: the file, created
    // but not yet written. Nobody holds it, so the store opens (it did not
    // with QLockFile: "in use by process 0", forever). The marker is
    // written before the lock file is made (a lock file
    // alone is no evidence of a store), so the store is marked already.
    VERIFY_OK(ObjectStore::open(root()));
    QFile lock(root() + QStringLiteral("/lock"));
    QVERIFY(lock.open(QIODevice::WriteOnly | QIODevice::Truncate));
    lock.close();
    VERIFY_OK(ObjectStore::open(root()));
    // Nor does a file naming a process that is gone.
    QVERIFY(lock.open(QIODevice::WriteOnly | QIODevice::Truncate));
    lock.write("999999\n");
    lock.close();
    VERIFY_OK(ObjectStore::open(root()));
}

// A child process writes half an object and dies without any cleanup (no
// destructor, no abort): the half file stays in tmp/, and the next open
// takes over the dead process's lock and clears it.
void TestStore::crashMidWriteLeavesNothing()
{
    const QByteArray content = randomBytes(1 << 20, 3);
    const Md5 key = md5Of(content);
    const pid_t child = ::fork();
    QVERIFY(child >= 0);
    if (child == 0) {
        auto store = ObjectStore::open(root());
        if (!store)
            ::_exit(2);
        auto writer = store->beginContent(key, quint64(content.size()));
        if (!writer || !(*writer)->write(QByteArrayView(content).first(content.size() / 2)))
            ::_exit(3);
        ::_exit(0);
    }
    int status = 0;
    QCOMPARE(::waitpid(child, &status, 0), child);
    QVERIFY(WIFEXITED(status));
    QCOMPARE(WEXITSTATUS(status), 0);
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 1);

    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    QVERIFY(!store->contains(StoreArea::Content, key));
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
}

// A child stores objects as fast as it can (streamed writes of random
// sizes, and whole puts) and is killed with SIGKILL after a random time, 25
// times over. After each kill the store opens, and every object in it
// proves itself again: nothing half written ever has an object's name, and
// no object the child had finished storing is lost.
//
// The child says through a pipe each time an object is stored, and the
// random time starts only after its first one: under load (the sanitizer
// stage beside compilers) the child may get no processor time at all
// within a fixed 5 to 60 ms, and a kill before its first object proves
// nothing about writes. Measured (own measurement, 300 runs of the
// sanitizer build, eight at a time beside a sanitizer build compiling,
// load average 13 to 14 on 22 threads): with a fixed time from the fork,
// 18 runs stored 25 objects or fewer in all 25 rounds (as few as 3) and
// failed that count, none for a lost or half-written object; with this
// wait, 300 of 300 passed, 66 to 290 objects.
void TestStore::killedAtRandomMoments()
{
    QRandomGenerator random(23);
    qint64 objects = 0;
    qint64 reported = 0;
    qint64 leftovers = 0;
    for (int round = 0; round < 25; ++round) {
        const quint32 seed = random.generate();
        int stored[2];
        QCOMPARE(::pipe2(stored, O_CLOEXEC), 0);
        const pid_t child = ::fork();
        QVERIFY(child >= 0);
        if (child == 0) {
            ::close(stored[0]);
            const auto tell = [&] {
                const char one = 1;
                if (::write(stored[1], &one, 1) != 1)
                    ::_exit(4);
            };
            auto store = ObjectStore::open(root());
            if (!store)
                ::_exit(2);
            QRandomGenerator generator(seed);
            for (int n = 0;; ++n) {
                const QByteArray content = randomBytes(qsizetype(generator.bounded(1, 400000)), generator.generate());
                if (n % 2 == 0) {
                    if (store->put(StoreArea::Content, md5Of(content), content))
                        tell();
                    continue;
                }
                auto writer = store->beginContent(md5Of(content), quint64(content.size()));
                if (!writer)
                    ::_exit(3);
                for (qsizetype at = 0; at < content.size(); at += 4096)
                    (void)(*writer)->write(QByteArrayView(content).sliced(at, std::min<qsizetype>(4096, content.size() - at)));
                if ((*writer)->commit())
                    tell();
            }
        }
        ::close(stored[1]);
        const auto closeRead = qScopeGuard([&] { ::close(stored[0]); });
        // The first object; a minute is far beyond any load measured.
        char byte = 0;
        pollfd first{stored[0], POLLIN, 0};
        const bool started = ::poll(&first, 1, 60000) == 1 && ::read(stored[0], &byte, 1) == 1;
        if (started) {
            ++reported;
            ::usleep(useconds_t(1000 * random.bounded(5, 60)));
        }
        ::kill(child, SIGKILL);
        int status = 0;
        QCOMPARE(::waitpid(child, &status, 0), child);
        QVERIFY2(started, "the child stored nothing within a minute");
        QVERIFY(WIFSIGNALED(status));
        char buffer[256];
        for (ssize_t got; (got = ::read(stored[0], buffer, sizeof buffer)) > 0;)
            reported += got;
        leftovers += filesUnder(root() + QStringLiteral("/tmp"));

        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
        QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
        const auto verified = store->verify();
        VERIFY_OK(verified);
        QVERIFY2(verified->removed.isEmpty(), qPrintable(verified->removed.join(u' ')));
        objects = verified->checked;
        // Stored and said so: still there. (One more may have been stored
        // in the moment between its rename and its word.)
        QVERIFY2(objects >= reported, qPrintable(QStringLiteral("%1 objects in the store, %2 stored").arg(objects).arg(reported)));
        QVERIFY(objects <= reported + round + 1);
    }
    qInfo("25 kills: %lld objects stored and proven, %lld half-written files found in tmp/ and cleared",
          static_cast<long long>(objects), static_cast<long long>(leftovers));
}

void TestStore::pruneKeepsOnlyTheNamedBuild()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    VERIFY_OK(store->put(StoreArea::Config, recorded().buildConfigKey, recorded().buildConfig));
    VERIFY_OK(store->put(StoreArea::Config, recorded().cdnConfigKey, recorded().cdnConfig));
    VERIFY_OK(store->put(StoreArea::Encoded, recorded().encodingKey, recorded().encoding));
    VERIFY_OK(store->put(StoreArea::Encoded, recorded().installKey, recorded().install));
    for (const QString &name : recorded().indexes)
        VERIFY_OK(store->put(StoreArea::Index, *md5FromHex(name), recorded().index(name)));
    // Another build's config, and game content.
    const QByteArray oldConfig("# an older build config\nroot = 00000000000000000000000000000000\n");
    VERIFY_OK(store->put(StoreArea::Config, md5Of(oldConfig), oldConfig));
    for (quint32 i = 0; i < 20; ++i) {
        const QByteArray content = randomBytes(5000, i);
        VERIFY_OK(store->put(StoreArea::Content, md5Of(content), content));
    }
    // Strays: a file with no object's name, a stray temporary file.
    QFile junk(root() + QStringLiteral("/blte/notes.txt"));
    QVERIFY(junk.open(QIODevice::WriteOnly));
    junk.write("junk");
    junk.close();
    QFile part(root() + QStringLiteral("/tmp/leftover.part"));
    QVERIFY(part.open(QIODevice::WriteOnly));
    part.write("half");
    part.close();

    const auto before = store->usage();
    VERIFY_OK(before);
    QCOMPARE(before->content.objects, 20);
    QCOMPARE(before->config.objects, 3);
    QCOMPARE(before->strays.objects, 1);
    QCOMPARE(before->temporary.objects, 1);

    const auto pruned = store->prune(StoreKeep{{recorded().buildConfigKey}, {recorded().cdnConfigKey}});
    VERIFY_OK(pruned);
    QCOMPARE(pruned->removed.content.objects, 20);
    QCOMPARE(pruned->removed.config.objects, 1);
    QCOMPARE(pruned->removed.strays.objects, 1);
    QCOMPARE(pruned->removed.temporary.objects, 1);
    const auto after = store->usage();
    VERIFY_OK(after);
    QCOMPARE(after->content.objects, 0);
    QCOMPARE(after->config.objects, 2);
    QCOMPARE(after->encoded.objects, 2);
    // Every recorded index belongs to an archive the CDN config lists.
    QCOMPARE(qsizetype(after->index.objects), recorded().indexes.size());
    QCOMPARE(after->strays.objects, 0);
    QCOMPARE(after->temporary.objects, 0);
    const qint64 metadata = after->config.bytes + after->encoded.bytes + after->index.bytes;
    qInfo("after prune: %lld bytes of metadata, no content", static_cast<long long>(metadata));
    QVERIFY(metadata < 8 * 1024 * 1024);
}

void TestStore::pruneWithoutKeepDropsOnlyContent()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    VERIFY_OK(store->put(StoreArea::Config, recorded().buildConfigKey, recorded().buildConfig));
    const QByteArray content = randomBytes(5000, 9);
    VERIFY_OK(store->put(StoreArea::Content, md5Of(content), content));
    VERIFY_OK(store->prune({}));
    QVERIFY(store->contains(StoreArea::Config, recorded().buildConfigKey));
    QVERIFY(!store->contains(StoreArea::Content, md5Of(content)));
    // The fan-out directory went too, and a later write makes it again.
    QCOMPARE(QDir(root() + QStringLiteral("/content")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size(), 0);
    VERIFY_OK(store->put(StoreArea::Content, md5Of(content), content));
}

void TestStore::pruneRefusesUnknownBuild()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    const QByteArray content = randomBytes(5000, 10);
    VERIFY_OK(store->put(StoreArea::Content, md5Of(content), content));
    const auto pruned = store->prune(StoreKeep{{recorded().buildConfigKey}, {}});
    QVERIFY(!pruned);
    QVERIFY(store->contains(StoreArea::Content, md5Of(content)));
}

void TestStore::verifyRemovesChangedObjects()
{
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    const QByteArray content = randomBytes(5000, 11);
    VERIFY_OK(store->put(StoreArea::Content, md5Of(content), content));
    VERIFY_OK(store->put(StoreArea::Index, *md5FromHex(recorded().indexes.at(1)), recorded().index(recorded().indexes.at(1))));
    // Changed on disk after it was stored.
    QFile file(store->pathOf(StoreArea::Content, md5Of(content)));
    QVERIFY(file.open(QIODevice::ReadWrite));
    file.seek(10);
    file.write("X");
    file.close();
    const auto verified = store->verify();
    VERIFY_OK(verified);
    QCOMPARE(verified->checked, 2);
    QCOMPARE(verified->removed.size(), 1);
    QVERIFY(!store->contains(StoreArea::Content, md5Of(content)));
    QVERIFY(store->contains(StoreArea::Index, *md5FromHex(recorded().indexes.at(1))));
}

void TestStore::commandLine()
{
    {
        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
        VERIFY_OK(store->put(StoreArea::Config, recorded().buildConfigKey, recorded().buildConfig));
        VERIFY_OK(store->put(StoreArea::Content, md5Of("file"), "file"));
    }
    Run status = run({QStringLiteral("store"), QStringLiteral("status"), QStringLiteral("--store"), root(), QStringLiteral("--json")});
    QCOMPARE(status.status, 0);
    const QJsonObject usage = QJsonDocument::fromJson(status.out.toUtf8()).object().value(QLatin1String("usage")).toObject();
    QCOMPARE(usage.value(QLatin1String("content")).toObject().value(QLatin1String("objects")).toInt(), 1);
    QCOMPARE(usage.value(QLatin1String("config")).toObject().value(QLatin1String("objects")).toInt(), 1);

    Run pruned = run({QStringLiteral("store"), QStringLiteral("prune"), QStringLiteral("--store"), root(), QStringLiteral("--keep-build"),
                      toHex(recorded().buildConfigKey)});
    QCOMPARE(pruned.status, 0);
    QVERIFY2(pruned.out.contains(QLatin1String("removed:")), qPrintable(pruned.out));
    Run verified = run({QStringLiteral("store"), QStringLiteral("verify"), QStringLiteral("--store"), root(), QStringLiteral("--json")});
    QCOMPARE(verified.status, 0);
    QCOMPARE(QJsonDocument::fromJson(verified.out.toUtf8()).object().value(QLatin1String("checked")).toInt(), 1);

    QCOMPARE(run({QStringLiteral("store")}).status, 1);
    QCOMPARE(run({QStringLiteral("store"), QStringLiteral("clean")}).status, 1);
    QCOMPARE(run({QStringLiteral("store"), QStringLiteral("status"), QStringLiteral("--keep-build"), toHex(recorded().buildConfigKey)}).status, 1);
    QCOMPARE(run({QStringLiteral("store"), QStringLiteral("prune"), QStringLiteral("--store"), root(), QStringLiteral("--keep-cdn"),
                  QStringLiteral("xyz")})
                 .status,
             1);
}

QTEST_GUILESS_MAIN(TestStore)
#include "tst_store.moc"

namespace {

// Every entry under `directory` with its type, size, mode, time and bytes,
// so a comparison shows any change at all.
QStringList snapshot(const QString &directory)
{
    QStringList lines;
    QDirIterator it(directory, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        struct stat status{};
        ::lstat(QFile::encodeName(info.filePath()).constData(), &status);
        QString line = QStringLiteral("%1 %2 %3 %4.%5").arg(info.filePath()).arg(status.st_mode, 0, 8).arg(status.st_size)
                           .arg(status.st_mtim.tv_sec).arg(status.st_mtim.tv_nsec);
        if (info.isFile() && !info.isSymLink()) {
            QFile file(info.filePath());
            if (file.open(QIODevice::ReadOnly))
                line += u' ' + QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Md5).toHex());
        }
        if (info.isSymLink())
            line += QStringLiteral(" -> ") + info.symLinkTarget();
        lines.append(line);
    }
    lines.sort();
    return lines;
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(bytes);
}

} // namespace

void TestStore::aForeignDirectoryIsLeftUntouched()
{
    // A directory of someone's own files, some of them with the names the
    // store uses: opening it as a store must fail and change nothing.
    const QString foreign = m_dir->filePath(QStringLiteral("documents"));
    writeFile(foreign + QStringLiteral("/lock"), "the combination of my bike lock\n");
    writeFile(foreign + QStringLiteral("/tmp/draft.txt"), "a draft I am still writing\n");
    writeFile(foreign + QStringLiteral("/content/notes.txt"), "notes\n");
    writeFile(foreign + QStringLiteral("/photo.jpg"), randomBytes(5000, 9));
    const QStringList before = snapshot(foreign);
    const auto store = ObjectStore::open(foreign);
    QVERIFY2(!store, "a foreign directory was opened as a store");
    QVERIFY2(store.error().message.contains(QLatin1String("not a Tavern store")), qPrintable(store.error().message));
    QCOMPARE(snapshot(foreign), before);
    // Nor does the command line touch it.
    QCOMPARE(run({QStringLiteral("store"), QStringLiteral("prune"), QStringLiteral("--store"), foreign}).status, 1);
    QCOMPARE(run({QStringLiteral("store"), QStringLiteral("verify"), QStringLiteral("--store"), foreign}).status, 1);
    QCOMPARE(snapshot(foreign), before);
}

void TestStore::homeAndRootAreRefused()
{
    const QString home = m_dir->filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(home));
    const QByteArray savedHome = qgetenv("HOME");
    qputenv("HOME", QFile::encodeName(home));
    const auto restore = qScopeGuard([&savedHome] { qputenv("HOME", savedHome); });
    for (const QString &root : {QStringLiteral("/"), home, m_dir->path(), home + QStringLiteral("/.")}) {
        const auto store = ObjectStore::open(root);
        QVERIFY2(!store, qPrintable(root));
        QVERIFY2(store.error().message.contains(QLatin1String("cannot be the store")), qPrintable(store.error().message));
    }
    QCOMPARE(QDir(home).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(), 0);
    // Below the home directory is fine (the default is ~/.cache/tavern/store).
    VERIFY_OK(ObjectStore::open(home + QStringLiteral("/.cache/tavern/store")));
}

void TestStore::aLinkInPlaceOfAnAreaIsRefused()
{
    {
        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
    }
    // tmp/ replaced by a link to a directory of other files: opening the
    // store clears tmp/, which must never reach through the link.
    const QString elsewhere = m_dir->filePath(QStringLiteral("elsewhere"));
    writeFile(elsewhere + QStringLiteral("/precious.txt"), "keep me\n");
    QVERIFY(QDir(root() + QStringLiteral("/tmp")).removeRecursively());
    QVERIFY(QFile::link(elsewhere, root() + QStringLiteral("/tmp")));
    const auto store = ObjectStore::open(root());
    QVERIFY(!store);
    QVERIFY(QFileInfo::exists(elsewhere + QStringLiteral("/precious.txt")));
    // The same for an area.
    QVERIFY(QFile::remove(root() + QStringLiteral("/tmp")));
    QVERIFY(QDir(root() + QStringLiteral("/content")).removeRecursively());
    QVERIFY(QFile::link(elsewhere, root() + QStringLiteral("/content")));
    auto again = ObjectStore::open(root());
    if (again) {
        QVERIFY(!again->prune({}));
    }
    QVERIFY(QFileInfo::exists(elsewhere + QStringLiteral("/precious.txt")));
}

void TestStore::aMarkedStoreOpensAgain()
{
    {
        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
        VERIFY_OK(store->put(StoreArea::Content, md5Of("x"), "x"));
    }
    const QJsonObject marker = QJsonDocument::fromJson([this] {
        QFile file(root() + QStringLiteral("/tavern-store.json"));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }()).object();
    QCOMPARE(marker.value(QLatin1String("format")).toInt(), 1);
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    QVERIFY(store->contains(StoreArea::Content, md5Of("x")));
    // A marker of a format this Tavern does not know: refused, untouched.
    store = makeError(ErrorKind::Io, QString());
    writeFile(root() + QStringLiteral("/tavern-store.json"), "{\"format\": 99, \"kind\": \"tavern-store\"}\n");
    const QStringList before = snapshot(root());
    QVERIFY(!ObjectStore::open(root()));
    QCOMPARE(snapshot(root()), before);
}

void TestStore::anEarlierStoreIsRecognised()
{
    // What the store looked like before it carried a marker: only its own
    // names, objects under their keys, a lock file with a process number.
    const QByteArray config = recorded().buildConfig;
    writeFile(root() + QStringLiteral("/lock"), "4242\n");
    writeFile(root() + QStringLiteral("/config/") + toHex(recorded().buildConfigKey), config);
    writeFile(root() + QStringLiteral("/content/") + toHex(md5Of("y")).left(2) + u'/' + toHex(md5Of("y")), "y");
    writeFile(root() + QStringLiteral("/tmp/0123456789abcdef.part"), "half");
    QVERIFY(QDir().mkpath(root() + QStringLiteral("/blte")));
    QVERIFY(QDir().mkpath(root() + QStringLiteral("/index")));
    auto store = ObjectStore::open(root());
    VERIFY_OK(store);
    QVERIFY(store->contains(StoreArea::Config, recorded().buildConfigKey));
    QVERIFY(QFileInfo::exists(root() + QStringLiteral("/tavern-store.json")));
    QCOMPARE(filesUnder(root() + QStringLiteral("/tmp")), 0);
}

void TestStore::readOnlyOpeningWritesNothing()
{
    // Nothing there: an empty store, and nothing is created.
    {
        auto store = ObjectStore::openReadOnly(root());
        VERIFY_OK(store);
        QVERIFY(!store->writable());
        QVERIFY(!store->contains(StoreArea::Config, recorded().buildConfigKey));
        QVERIFY(!store->put(StoreArea::Content, md5Of("z"), "z"));
    }
    QVERIFY(!QFileInfo::exists(root()));
    {
        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
        VERIFY_OK(store->put(StoreArea::Config, recorded().buildConfigKey, recorded().buildConfig));
    }
    writeFile(root() + QStringLiteral("/tmp/0123456789abcdef.part"), "a write another process is making");
    const QStringList before = snapshot(root());
    {
        // While a writer holds the store, too.
        auto writer = ObjectStore::open(root());
        VERIFY_OK(writer);
        writeFile(root() + QStringLiteral("/tmp/fedcba9876543210.part"), "in flight");
        const QStringList during = snapshot(root());
        auto store = ObjectStore::openReadOnly(root());
        VERIFY_OK(store);
        QVERIFY(store->contains(StoreArea::Config, recorded().buildConfigKey));
        VERIFY_OK(store->read(StoreArea::Config, recorded().buildConfigKey));
        QCOMPARE(snapshot(root()), during);
    }
    Q_UNUSED(before);
    // A foreign directory is refused read-only as well.
    const QString foreign = m_dir->filePath(QStringLiteral("documents"));
    writeFile(foreign + QStringLiteral("/photo.jpg"), "jpeg");
    QVERIFY(!ObjectStore::openReadOnly(foreign));
}

namespace {

// Runs `body` in a child process that has its own user and mount namespace
// (unprivileged: the kernel lets a user map itself in a new user namespace,
// where it may mount), so a bind mount can be made without root and is gone
// with the child. Returns the child's exit status; 77 when the system does
// not allow such namespaces.
template<typename Body>
int inOwnMountNamespace(Body body)
{
    const uid_t uid = ::getuid();
    const gid_t gid = ::getgid();
    const pid_t child = ::fork();
    if (child < 0)
        return -1;
    if (child == 0) {
        if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0)
            ::_exit(77);
        auto put = [](const char *path, const QByteArray &text) {
            const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
            const bool done = fd >= 0 && ::write(fd, text.constData(), std::size_t(text.size())) == text.size();
            if (fd >= 0)
                ::close(fd);
            return done;
        };
        // The same ids inside as outside, so ownership checks see this user.
        if (!put("/proc/self/setgroups", "deny") || !put("/proc/self/uid_map", QByteArray::number(uid) + ' ' + QByteArray::number(uid) + " 1")
            || !put("/proc/self/gid_map", QByteArray::number(gid) + ' ' + QByteArray::number(gid) + " 1"))
            ::_exit(77);
        if (::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
            ::_exit(77);
        ::_exit(body());
    }
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

} // namespace

void TestStore::aBindMountIsNeverCrossed_data()
{
    QTest::addColumn<bool>("byHand");
    QTest::addColumn<bool>("procOnly");
    QTest::newRow("openat2") << false << false;
    // The walk component by component, for a kernel without openat2.
    QTest::newRow("by hand") << true << false;
    // And with the mount id from /proc alone (a kernel without statx's mount id and name_to_handle_at's).
    QTest::newRow("by hand, /proc") << true << true;
}

void TestStore::aBindMountIsNeverCrossed()
{
    // A bind mount of the same file system inside a tree
    // that is removed, or in the way of directories that are made, has the
    // same st_dev as its parent. Neither removal nor creation may go into
    // it: the mounted directory's files stay, nothing is made in it.
    QFETCH(bool, byHand);
    QFETCH(bool, procOnly);
    const QString tree = m_dir->filePath(QStringLiteral("tree"));
    const QString victim = m_dir->filePath(QStringLiteral("victim"));
    writeFile(victim + QStringLiteral("/keep.txt"), "not part of the tree\n");
    writeFile(tree + QStringLiteral("/discard/file.txt"), "part of the tree\n");
    QVERIFY(QDir().mkpath(tree + QStringLiteral("/discard/inner")));
    const QByteArray treePath = QFile::encodeName(tree);
    const QByteArray mountPoint = QFile::encodeName(tree + QStringLiteral("/discard/inner"));
    const QByteArray victimPath = QFile::encodeName(victim);
    const int status = inOwnMountNamespace([&]() -> int {
        if (::mount(victimPath.constData(), mountPoint.constData(), nullptr, MS_BIND, nullptr) != 0)
            return 77;
        fs::testing::handWalkOnly = byHand;
        fs::testing::procMountIdOnly = procOnly;
        const auto root = fs::openDirectory(QFile::decodeName(treePath));
        if (!root)
            return 64;
        // One bit per thing that went wrong: 1 a directory was made through
        // the mount point, 2 the removal said it succeeded, 4 it deleted
        // the mounted directory's file.
        int wrong = 0;
        if (fs::makeDirectoriesBeneath(root->get(), QStringLiteral("discard/inner/made"), QStringLiteral("made")))
            wrong |= 1;
        struct stat status{};
        if (::stat((victimPath + "/made").constData(), &status) == 0)
            wrong |= 1;
        if (fs::removeAt(root->get(), "discard", QStringLiteral("discard")))
            wrong |= 2;
        if (::stat((victimPath + "/keep.txt").constData(), &status) != 0)
            wrong |= 4;
        return wrong;
    });
    if (status == 77)
        QSKIP("this system does not let a user make a mount namespace");
    QCOMPARE(status, 0);
    QVERIFY(QFileInfo::exists(victim + QStringLiteral("/keep.txt")));
}

void TestStore::aLockFileAloneIsNoEarlierStore()
{
    // A directory of someone else's with nothing but a
    // file "lock" holding digits (or with that and a tmp/ of part files) is
    // no evidence of an earlier store; it is refused and nothing in it is
    // changed (the lock is not truncated, no marker appears).
    const QString foreign = m_dir->filePath(QStringLiteral("foreign"));
    writeFile(foreign + QStringLiteral("/lock"), "4242\n");
    QStringList before = snapshot(foreign);
    auto store = ObjectStore::open(foreign);
    QVERIFY2(!store, "a numeric lock alone was taken for a store");
    QCOMPARE(snapshot(foreign), before);
    writeFile(foreign + QStringLiteral("/tmp/0123456789abcdef.part"), "half");
    QVERIFY(QDir().mkpath(foreign + QStringLiteral("/content")));
    before = snapshot(foreign);
    store = ObjectStore::open(foreign);
    QVERIFY2(!store, "a lock, tmp/ and one area were taken for a store");
    QCOMPARE(snapshot(foreign), before);
}

void TestStore::anInterruptedFirstMarkingIsTakenUpAgain()
{
    // A Tavern killed while it wrote the first marker
    // leaves the marker's part file; the next open must take the store up
    // again (no file to delete by hand). The bytes of the marker are known,
    // so only a part file holding a beginning of them is the store's own.
    const QByteArray marker = QJsonDocument(QJsonObject{{QStringLiteral("kind"), QStringLiteral("tavern-store")},
                                                        {QStringLiteral("format"), 1}})
                                  .toJson(QJsonDocument::Compact)
                              + '\n';
    const QString part = root() + QStringLiteral("/tavern-store.json.part");
    // A new store, killed in the middle of the write (the name the earlier
    // code used, and the per-writer names).
    for (const QString &name : {QStringLiteral("tavern-store.json.part"), QStringLiteral("tavern-store.json.part-a1B2c3")}) {
        QVERIFY(QDir(root()).removeRecursively());
        writeFile(root() + u'/' + name, marker.left(12));
        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
        VERIFY_OK(store->put(StoreArea::Content, md5Of("x"), "x"));
        QVERIFY(QFileInfo::exists(root() + QStringLiteral("/tavern-store.json")));
        QVERIFY2(!QFileInfo::exists(root() + u'/' + name), qPrintable(name));
    }
    // An earlier store, killed the same way.
    QVERIFY(QDir(root()).removeRecursively());
    writeFile(root() + QStringLiteral("/lock"), "4242\n");
    for (const char *area : {"config", "content", "blte", "index", "tmp"})
        QVERIFY(QDir().mkpath(root() + u'/' + QLatin1String(area)));
    writeFile(part, marker);
    {
        auto store = ObjectStore::open(root());
        VERIFY_OK(store);
    }
    QVERIFY(!QFileInfo::exists(part));
    // Other bytes under that name are not the store's: refused, untouched.
    const QString other = m_dir->filePath(QStringLiteral("other"));
    writeFile(other + QStringLiteral("/tavern-store.json.part"), "my own notes\n");
    const QStringList before = snapshot(other);
    QVERIFY(!ObjectStore::open(other));
    QCOMPARE(snapshot(other), before);
}

void TestStore::anEarlierFirstMarkingKilledBeforeItsAreasIsTakenUp()
{
    // The Tavern before the per-writer part
    // names made a new store in this order: the lock with its process
    // number, the marker's part file "tavern-store.json.part", the marker,
    // then the areas. Killed while it wrote the part, it left exactly the
    // lock and a beginning of the marker in the part. That is the store's
    // own: opened read-only and writable, the store is taken up. A numeric
    // lock with a part file of another name, or with other bytes, is not.
    const QByteArray marker = QJsonDocument(QJsonObject{{QStringLiteral("kind"), QStringLiteral("tavern-store")},
                                                        {QStringLiteral("format"), 1}})
                                  .toJson(QJsonDocument::Compact)
                              + '\n';
    const QString interrupted = m_dir->filePath(QStringLiteral("interrupted-store"));
    writeFile(interrupted + QStringLiteral("/lock"), "1234\n");
    writeFile(interrupted + QStringLiteral("/tavern-store.json.part"), marker.left(12));
    {
        auto status = ObjectStore::openReadOnly(interrupted);
        VERIFY_OK(status);
    }
    {
        auto store = ObjectStore::open(interrupted);
        VERIFY_OK(store);
        VERIFY_OK(store->put(StoreArea::Content, md5Of("x"), "x"));
    }
    QVERIFY(QFileInfo::exists(interrupted + QStringLiteral("/tavern-store.json")));
    QVERIFY(!QFileInfo::exists(interrupted + QStringLiteral("/tavern-store.json.part")));
    for (const auto &[name, bytes] : {std::pair{QStringLiteral("tavern-store.json.part-a1B2c3"), marker.left(12)},
                                      std::pair{QStringLiteral("tavern-store.json.part"), QByteArray("my own notes\n")}}) {
        const QString other = m_dir->filePath(QStringLiteral("other-") + QString::number(qHash(name + QString::fromLatin1(bytes))));
        writeFile(other + QStringLiteral("/lock"), "1234\n");
        writeFile(other + u'/' + name, bytes);
        const QStringList before = snapshot(other);
        QVERIFY2(!ObjectStore::open(other), qPrintable(name));
        QCOMPARE(snapshot(other), before);
    }
}
