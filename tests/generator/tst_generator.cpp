// SPDX-License-Identifier: GPL-3.0-or-later
// The synthetic builds (tests/synthetic) the other tests stand on, checked
// by what does not come from the library itself: zlib inflates its
// streams, the engine's BLTE decoder and the ESpecs of the recorded build
// (verify_fixture_formats.py printed them) agree with its encoder, and the
// two Python tools that read real recordings read its recordings:
// tools/verify_fixture_formats.py measures every number the generator
// declares in expected.json, and bin/record-fixtures, recording the build
// from the local test server as it records Blizzard's, writes exactly the
// files the library writes. The same seed gives the same bytes.

#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <zlib.h>

#include "blte.h"
#include "blteencoder.h"
#include "deflate.h"
#include "recording.h"
#include "syntheticgame.h"
#include "testserver.h"

using namespace tavern;
using namespace tavern::test;

namespace {

QByteArray inflate(const QByteArray &stream, qsizetype size)
{
    QByteArray out(std::max<qsizetype>(size, 1), Qt::Uninitialized);
    uLongf length = uLongf(out.size());
    if (uncompress(reinterpret_cast<Bytef *>(out.data()), &length, reinterpret_cast<const Bytef *>(stream.constData()), uLong(stream.size()))
        != Z_OK)
        return QByteArray("inflate failed");
    out.resize(qsizetype(length));
    return out;
}

QByteArray pseudoRandom(qsizetype size, quint32 seed)
{
    QByteArray data(size, Qt::Uninitialized);
    quint32 state = seed;
    for (char &byte : data) {
        state = state * 1664525u + 1013904223u;
        byte = char(state >> 24);
    }
    return data;
}

// Every file under `directory`, relative path -> bytes.
QHash<QString, QByteArray> filesUnder(const QString &directory)
{
    QHash<QString, QByteArray> files;
    QDirIterator it(directory, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile file(path);
        if (file.open(QIODevice::ReadOnly))
            files.insert(QDir(directory).relativeFilePath(path), file.readAll());
    }
    return files;
}

QString python()
{
    return QStandardPaths::findExecutable(QStringLiteral("python3"));
}

// Runs a Python tool of the repository, the event loop turning meanwhile
// (the test server answers from it).
struct ToolRun {
    int status = -1;
    QString output;
};

ToolRun runTool(const QStringList &arguments, int timeoutMs = 120000)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(python(), QStringList{QStringLiteral("-I")} + arguments);
    ToolRun run;
    if (!process.waitForStarted())
        return run;
    QElapsedTimer clock;
    clock.start();
    while (process.state() != QProcess::NotRunning && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        process.waitForFinished(10);
    }
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished();
        run.output = QStringLiteral("timed out\n");
    }
    run.output += QString::fromUtf8(process.readAll());
    run.status = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    return run;
}

#define REQUIRE_PYTHON()                                                                                         \
    do {                                                                                                         \
        if (python().isEmpty())                                                                                  \
            QSKIP("needs python3 on PATH (the gate's tools need it too)");                                       \
    } while (false)

} // namespace

class TestGenerator : public QObject {
    Q_OBJECT

private slots:
    void zlibInflatesTheStreams_data()
    {
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("one byte") << QByteArray("x");
        QTest::newRow("every literal") << [] {
            QByteArray all;
            for (int i = 0; i < 256; ++i)
                all.append(char(i));
            return all;
        }();
        QTest::newRow("a long run") << QByteArray(100000, 'a');
        QTest::newRow("random") << pseudoRandom(70000, 1);
        // A repeat 32 768 bytes back: the longest distance deflate allows.
        const QByteArray block = pseudoRandom(32768, 2);
        QTest::newRow("repeat at the window's end") << block + block.left(1000);
        QTest::newRow("text") << QByteArray("the tavern keeper draws a card. ").repeated(500);
    }

    void zlibInflatesTheStreams()
    {
        QFETCH(QByteArray, data);
        const QByteArray stream = zlibStream(data);
        QCOMPARE(inflate(stream, data.size()), data);
        // The same input, the same stream.
        QCOMPARE(zlibStream(data), stream);
    }

    // The ESpecs of the recorded build's encoding table (tools/
    // verify_fixture_formats.py printed its ESpec dictionary) are inside the
    // grammar the encoder writes; other strings are not.
    void especGrammar()
    {
        for (const char *espec : {"b:256K*=z", "b:64K*=n", "b:64K*=z:6", "b:{11=n,1018952=n,475490=z}", "b:{15=n,475490=z,64K*=n}",
                                  "b:{485996=z,3688047=n}", "b:{22=n,106=z,13856=n,1773568=n,9120=n,1167360=n,*=z}"})
            QVERIFY2(parseEspec(espec).has_value(), espec);
        for (const char *espec : {"", "n", "z", "b:", "b:{}", "b:{*=n,4K=z}", "b:4K=x", "b:0=n", "b:{4K=n", "e:{...}", "b:4K*0=n"})
            QVERIFY2(!parseEspec(espec).has_value(), espec);
    }

    void encoderFollowsTheEspec_data()
    {
        QTest::addColumn<QByteArray>("espec");
        QTest::addColumn<qsizetype>("size");
        QTest::addColumn<QString>("modes");
        QTest::addColumn<QList<quint32>>("sizes");
        QTest::newRow("one stored chunk") << QByteArray("b:{*=n}") << qsizetype(5000) << QStringLiteral("N") << QList<quint32>{5000};
        QTest::newRow("64K stored chunks") << QByteArray("b:64K*=n") << qsizetype(150000) << QStringLiteral("NNN")
                                          << QList<quint32>{65536, 65536, 18928};
        QTest::newRow("stored then zlib") << QByteArray("b:{4K=n,*=z}") << qsizetype(10000) << QStringLiteral("NZ") << QList<quint32>{4096, 5904};
        QTest::newRow("counted blocks") << QByteArray("b:{1K*2=n,2K=z,*=n}") << qsizetype(6000) << QStringLiteral("NNZN")
                                        << QList<quint32>{1024, 1024, 2048, 1904};
        QTest::newRow("shorter than the blocks") << QByteArray("b:{4K=n,4K=z,*=n}") << qsizetype(100) << QStringLiteral("N")
                                                 << QList<quint32>{100};
        QTest::newRow("empty") << QByteArray("b:{*=z}") << qsizetype(0) << QStringLiteral("Z") << QList<quint32>{0};
    }

    void encoderFollowsTheEspec()
    {
        QFETCH(QByteArray, espec);
        QFETCH(qsizetype, size);
        QFETCH(QString, modes);
        QFETCH(QList<quint32>, sizes);
        const QByteArray content = pseudoRandom(size, 3);
        const BlteEncoded encoded = encodeBlte(content, espec);
        QCOMPARE(encoded.modes, modes);
        // The engine's decoder reads it back, chunk by chunk.
        const auto decoded = decodeBlte(encoded.object, BlteExpected{encoded.encodingKey, md5Of(content), quint64(encoded.object.size()),
                                                                     quint64(content.size())});
        QVERIFY2(decoded.ok(), decoded.ok() ? "" : qPrintable(decoded.error().message));
        QCOMPARE(decoded->content, content);
        QCOMPARE(decoded->headerSize, quint32(12 + 24 * sizes.size()));
        QList<quint32> chunkSizes;
        for (const BlteChunk &chunk : decoded->chunks)
            chunkSizes.append(chunk.decodedSize);
        QCOMPARE(chunkSizes, sizes);
    }

    void especOfChunksDescribesThem()
    {
        QCOMPARE(especOfChunks({{4096, 'N'}, {4096, 'Z'}, {4096, 'N'}, {100, 'Z'}}), QByteArray("b:{4K=n,4K=z,4K=n,*=z}"));
        QCOMPARE(especOfChunks({{65536, 'N'}, {65536, 'N'}, {65536, 'N'}, {7, 'N'}}), QByteArray("b:{64K*3=n,*=n}"));
        QCOMPARE(especOfChunks({{10, 'Z'}}), QByteArray("b:{*=z}"));
        for (const QByteArray &espec : {especOfChunks({{4096, 'N'}, {100, 'Z'}}), especOfChunks({{1000, 'N'}, {1000, 'N'}, {1, 'Z'}})})
            QVERIFY2(parseEspec(espec).has_value(), espec.constData());
    }

    // The standard builds are what syntheticgame.h says: the shapes the
    // tests rely on are there.
    void standardBuildsHaveTheirShape()
    {
        const StandardBuilds &builds = standardBuilds();
        const SyntheticBuild &base = builds.base;
        QCOMPARE(base.versionsName, QStringLiteral("0.1.0.1001.1"));
        QCOMPARE(builds.update.versionsName, QStringLiteral("0.1.1.1002.1"));
        // Three archives of new members, one of an earlier build.
        QCOMPARE(base.archiveList.size(), 4);
        QVERIFY(base.fileIndex.has_value());
        QVERIFY(base.facts.contentPages >= 4);
        QVERIFY(base.facts.encodedPages >= 2);
        QVERIFY(base.facts.especs.size() >= 6);
        QCOMPARE(base.facts.encodingModes, QStringLiteral("NZNNNNZ"));
        QCOMPARE(base.facts.installModes, QStringLiteral("ZN"));
        int multiChunk = 0, mixed = 0, loose = 0, twoBlocks = 0;
        for (const SyntheticObject &object : base.objects) {
            multiChunk += object.modes.size() > 1 ? 1 : 0;
            mixed += object.modes.contains(QLatin1Char('N')) && object.modes.contains(QLatin1Char('Z')) ? 1 : 0;
            loose += object.loose ? 1 : 0;
        }
        for (const SyntheticIndexFacts &index : base.facts.indexes)
            twoBlocks += index.blocks >= 2 ? 1 : 0;
        QVERIFY(multiChunk >= 10);
        QVERIFY(mixed >= 10);
        QVERIFY(loose >= 10);
        QVERIFY(twoBlocks >= 2);
        // Every selected file has a declared place (or none: left out).
        int declared = 0;
        for (const SyntheticFile &file : builds.game.files) {
            const bool selected = hasTags(file, {"OSX", "enUS", "Production"});
            QCOMPARE(builds.game.rules.contains(file.path), selected);
            declared += selected ? 1 : 0;
        }
        QVERIFY(declared > 350);
        // The update keeps every unchanged object where it was and puts the
        // new ones in a new archive or loose.
        const QList<SyntheticObject> fresh = builds.update.newObjects(base);
        QVERIFY(fresh.size() >= 10);
        for (auto it = builds.update.objects.cbegin(); it != builds.update.objects.cend(); ++it)
            if (base.objects.contains(it.key())) {
                QCOMPARE(it->path, base.objects.value(it.key()).path);
                QCOMPARE(it->offset, base.objects.value(it.key()).offset);
            }
        QCOMPARE(builds.update.archiveList.size(), base.archiveList.size() + 1);
    }

    void sameSeedSameBytes()
    {
        QTemporaryDir first, second, other;
        QVERIFY(first.isValid() && second.isValid() && other.isValid());
        writeRecording(standardBuilds().base, first.path());
        writeRecording(makeBuild(standardGame().files, standardGame().versionsName, standardGame().buildId, standardLayout()), second.path());
        const auto a = filesUnder(first.path());
        QVERIFY(a.size() > 10);
        QCOMPARE(filesUnder(second.path()), a);
        writeRecording(standardBuilds(7).base, other.path());
        const auto b = filesUnder(other.path());
        QCOMPARE(b.size() > 10, true);
        QVERIFY(a.value(QStringLiteral("0.1.0.1001.1-eu/versions")) != b.value(QStringLiteral("0.1.0.1001.1-eu/versions")));
    }

    // tools/referee/synthetic.json holds cascette-py's fingerprints of the
    // standard build; they are for this generator's output only. When the
    // generator changes, they must be made again with the independent
    // parser (tools/referee/run --write-synthetic), not edited by hand.
    void refereeFingerprintsAreForThisGenerator()
    {
        QFile file(QStringLiteral(TAVERN_SOURCE_ROOT "/tools/referee/synthetic.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject saved = QJsonDocument::fromJson(file.readAll()).object();
        const SyntheticBuild &build = standardBuilds().base;
        const QString encoding = toHex(build.encodingKey) + QStringLiteral(".encoding.decoded");
        const QString install = toHex(build.installKey) + QStringLiteral(".install.decoded");
        const char *again = "the synthetic build changed; make its fingerprints again: tools/referee/run --write-synthetic --build <build dir>";
        QVERIFY2(saved.contains(encoding) && saved.contains(install), again);
        QCOMPARE(saved.value(encoding).toObject().value(QStringLiteral("md5")).toString(), toHex(build.encodingContentKey));
        QCOMPARE(saved.value(install).toObject().value(QStringLiteral("md5")).toString(), toHex(build.installContentKey));
        QCOMPARE(saved.value(QStringLiteral("selected")).toObject().value(QStringLiteral("rows")).toInteger(),
                 standardBuilds().game.rules.size());
    }

    // tools/verify_fixture_formats.py reads every file the way it reads a
    // real recording, checks every format rule (hashes, page and block
    // checksums, key order, masks, chunk tables) and measures the numbers
    // the generator declared in expected.json.
    void independentReaderAgrees_data()
    {
        QTest::addColumn<bool>("withFileIndex");
        QTest::addColumn<QByteArray>("locale");
        QTest::newRow("as recorded") << false << QByteArray("enUS");
        QTest::newRow("with the loose-object index") << true << QByteArray("enUS");
    }

    void independentReaderAgrees()
    {
        REQUIRE_PYTHON();
        QFETCH(bool, withFileIndex);
        QFETCH(QByteArray, locale);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        RecordingOptions options;
        options.withFileIndex = withFileIndex;
        options.locale = locale;
        const QString base = writeRecording(standardBuilds().base, root.path(), options);
        const QString update = writeRecording(standardBuilds().update, root.path(), options);
        const ToolRun run = runTool({QStringLiteral(TAVERN_SOURCE_ROOT "/tools/verify_fixture_formats.py"), base, update});
        QVERIFY2(run.status == 0, qPrintable(run.output));
        QCOMPARE(run.output.count(QStringLiteral("every format rule holds; the numbers equal expected.json")), 2);
        if (withFileIndex)
            QVERIFY2(run.output.contains(QStringLiteral("loose-object index")), qPrintable(run.output));
    }

    // A changed byte is found: the reader is not just agreeing.
    void independentReaderRefusesAChangedByte()
    {
        REQUIRE_PYTHON();
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString base = writeRecording(standardBuilds().base, root.path());
        QFile expected(base + QStringLiteral("/expected.json"));
        QVERIFY(expected.open(QIODevice::ReadOnly));
        QJsonObject facts = QJsonDocument::fromJson(expected.readAll()).object();
        expected.close();
        QJsonObject install = facts.value(QStringLiteral("install")).toObject();
        install.insert(QStringLiteral("selected_files"), install.value(QStringLiteral("selected_files")).toInt() + 1);
        facts.insert(QStringLiteral("install"), install);
        QVERIFY(expected.open(QIODevice::WriteOnly | QIODevice::Truncate));
        expected.write(QJsonDocument(facts).toJson());
        expected.close();
        const ToolRun run = runTool({QStringLiteral(TAVERN_SOURCE_ROOT "/tools/verify_fixture_formats.py"), base});
        QCOMPARE(run.status, 1);
        QVERIFY2(run.output.contains(QStringLiteral("install.selected_files")), qPrintable(run.output));
    }

    // bin/record-fixtures records the build from the local server the way it
    // records Blizzard's patch service and CDN: the files are the ones the
    // library writes, byte for byte, and index.json lists the same records
    // (only the URLs name the local server).
    void recordFixturesWritesTheSameRecording()
    {
        REQUIRE_PYTHON();
        const SyntheticBuild &build = standardBuilds().base;
        TestServer server;
        QVERIFY(server.listen());
        serveBuild(server, build);
        QTemporaryDir recorded, written;
        QVERIFY(recorded.isValid() && written.isValid());
        const QString base = server.base().toString(QUrl::StripTrailingSlash);
        const ToolRun run = runTool({QStringLiteral(TAVERN_SOURCE_ROOT "/bin/record-fixtures"), QStringLiteral("--region"), QStringLiteral("eu"),
                                     QStringLiteral("--patch-service"), base + QStringLiteral("/hsb"), QStringLiteral("--cdn-base"), base,
                                     QStringLiteral("--out"), recorded.path(), QStringLiteral("--cache"), recorded.filePath(QStringLiteral("cache"))});
        QVERIFY2(run.status == 0, qPrintable(run.output));
        const QString directory = writeRecording(build, written.path());
        const QString name = QFileInfo(directory).fileName();
        auto fromTool = filesUnder(recorded.filePath(name));
        auto fromLibrary = filesUnder(directory);
        const QByteArray toolIndex = fromTool.take(QStringLiteral("index.json"));
        const QByteArray libraryIndex = fromLibrary.take(QStringLiteral("index.json"));
        // expected.json is the generator's; record-fixtures does not write one.
        QVERIFY(fromLibrary.remove(QStringLiteral("expected.json")));
        QCOMPARE(QStringList(fromTool.keys()).size(), QStringList(fromLibrary.keys()).size());
        for (auto it = fromLibrary.cbegin(); it != fromLibrary.cend(); ++it)
            QVERIFY2(fromTool.value(it.key()) == it.value(), qPrintable(it.key()));
        const auto records = [](const QByteArray &index) {
            QList<QJsonObject> list;
            for (const QJsonValue &value : QJsonDocument::fromJson(index).object().value(QStringLiteral("files")).toArray()) {
                QJsonObject record = value.toObject();
                record.remove(QStringLiteral("url"));
                list.append(record);
            }
            return list;
        };
        QCOMPARE(records(toolIndex), records(libraryIndex));
    }
};

QTEST_GUILESS_MAIN(TestGenerator)
#include "tst_generator.moc"
