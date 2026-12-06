// SPDX-License-Identifier: GPL-3.0-or-later
// The command line's contract: what each command prints, the exit status, and
// that errors go to standard error, as text or as JSON.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "commandline.h"
#include "version.h"

#include <tuple>
#include <utility>

namespace {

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
    result.status = tavern::runCommandLine(arguments, out, err);
    out.flush();
    err.flush();
    return result;
}

QJsonObject parseObject(const QString &text)
{
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return {};
    return document.object();
}

} // namespace

class CommandLineTests : public QObject {
    Q_OBJECT

    // Every tavern command these tests start runs under a fake HOME and
    // fake XDG directories (commands read the settings file that
    // names the Tavern folder), so nothing of the user's is read.
    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("HOME", QFile::encodeName(m_home.path()));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(m_home.filePath(QStringLiteral(".config"))));
        qputenv("XDG_DATA_HOME", QFile::encodeName(m_home.filePath(QStringLiteral(".local/share"))));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(m_home.filePath(QStringLiteral(".cache"))));
        qputenv("XDG_STATE_HOME", QFile::encodeName(m_home.filePath(QStringLiteral(".local/state"))));
    }

    void versionPrintsTheVersion_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("option") << QStringList{QStringLiteral("--version")};
        QTest::newRow("command") << QStringList{QStringLiteral("version")};
    }

    void versionPrintsTheVersion()
    {
        QFETCH(QStringList, arguments);
        const Run result = run(arguments);
        QCOMPARE(result.status, 0);
        QCOMPARE(result.out, QStringLiteral("tavern %1\n").arg(QString::fromLatin1(tavern::version)));
        QVERIFY(result.err.isEmpty());
    }

    void versionAsJson_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("json after") << QStringList{QStringLiteral("--version"), QStringLiteral("--json")};
        QTest::newRow("json before") << QStringList{QStringLiteral("--json"), QStringLiteral("version")};
    }

    void versionAsJson()
    {
        QFETCH(QStringList, arguments);
        const Run result = run(arguments);
        QCOMPARE(result.status, 0);
        const QJsonObject object = parseObject(result.out);
        QCOMPARE(object.value(QStringLiteral("name")).toString(), QStringLiteral("tavern"));
        QCOMPARE(object.value(QStringLiteral("version")).toString(), QString::fromLatin1(tavern::version));
        QVERIFY(result.err.isEmpty());
    }

    void helpListsEveryCommand_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("nothing") << QStringList{};
        QTest::newRow("command") << QStringList{QStringLiteral("help")};
        QTest::newRow("long option") << QStringList{QStringLiteral("--help")};
        QTest::newRow("short option") << QStringList{QStringLiteral("-h")};
    }

    void helpListsEveryCommand()
    {
        QFETCH(QStringList, arguments);
        const Run result = run(arguments);
        QCOMPARE(result.status, 0);
        QVERIFY(result.out.startsWith(QStringLiteral("Usage: tavern")));
        QVERIFY(result.out.contains(QStringLiteral("  version")));
        QVERIFY(result.out.contains(QStringLiteral("  help")));
        QVERIFY(result.out.contains(QStringLiteral("--json")));
        QVERIFY(result.err.isEmpty());
    }

    void helpAsJson()
    {
        const Run result = run({QStringLiteral("help"), QStringLiteral("--json")});
        QCOMPARE(result.status, 0);
        const QJsonArray commands = parseObject(result.out).value(QStringLiteral("commands")).toArray();
        QStringList names;
        for (const QJsonValue &command : commands)
            names.append(command.toObject().value(QStringLiteral("name")).toString());
        QCOMPARE(names, (QStringList{QStringLiteral("help"), QStringLiteral("version"), QStringLiteral("plan"), QStringLiteral("store")}));
    }

    void errorsExitWithOneOnStandardError_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QString>("message");
        QTest::newRow("unknown command") << QStringList{QStringLiteral("frobnicate")}
                                         << QStringLiteral("unknown command 'frobnicate'");
        QTest::newRow("unknown option") << QStringList{QStringLiteral("--frobnicate")}
                                        << QStringLiteral("unknown option '--frobnicate'");
        QTest::newRow("extra argument") << QStringList{QStringLiteral("version"), QStringLiteral("now")}
                                        << QStringLiteral("'version' takes no arguments, got 'now'");
        QTest::newRow("argument to help") << QStringList{QStringLiteral("help"), QStringLiteral("version")}
                                          << QStringLiteral("'help' takes no arguments");
    }

    void errorsExitWithOneOnStandardError()
    {
        QFETCH(QStringList, arguments);
        QFETCH(QString, message);
        const Run result = run(arguments);
        QCOMPARE(result.status, 1);
        QVERIFY(result.out.isEmpty());
        QVERIFY2(result.err.startsWith(QStringLiteral("tavern: ")), qPrintable(result.err));
        QVERIFY2(result.err.contains(message), qPrintable(result.err));
    }

    void errorsAsJson_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("unknown command") << QStringList{QStringLiteral("frobnicate"), QStringLiteral("--json")};
        // --json after the bad option still applies: it is looked for first.
        QTest::newRow("unknown option") << QStringList{QStringLiteral("--frobnicate"), QStringLiteral("--json")};
    }

    void errorsAsJson()
    {
        QFETCH(QStringList, arguments);
        const Run result = run(arguments);
        QCOMPARE(result.status, 1);
        QVERIFY(result.out.isEmpty());
        QVERIFY2(parseObject(result.err).value(QStringLiteral("error")).toString().startsWith(QStringLiteral("unknown")),
                 qPrintable(result.err));
    }

    // --- the tavern program, with every command linked in ---------------------
    void theProgramListsEveryCommandWithItsOptions()
    {
        QProcess tavern;
        tavern.start(QStringLiteral(TAVERN_BINARY), {QStringLiteral("help"), QStringLiteral("--json")});
        QVERIFY(tavern.waitForFinished(10000));
        QCOMPARE(tavern.exitCode(), 0);
        const QJsonArray commands = parseObject(QString::fromUtf8(tavern.readAllStandardOutput())).value(QStringLiteral("commands")).toArray();
        QStringList names;
        for (const QJsonValue &command : commands) {
            const QJsonObject object = command.toObject();
            const QString name = object.value(QStringLiteral("name")).toString();
            names.append(name);
            // Every command but help and version takes options, and each
            // has a description.
            const QJsonArray options = object.value(QStringLiteral("options")).toArray();
            QVERIFY2(name == QLatin1String("help") || name == QLatin1String("version") || !options.isEmpty(), qPrintable(name));
            for (const QJsonValue &option : options)
                QVERIFY2(!option.toObject().value(QStringLiteral("description")).toString().isEmpty(), qPrintable(name));
        }
        QCOMPARE(names, (QStringList{QStringLiteral("help"), QStringLiteral("version"), QStringLiteral("plan"), QStringLiteral("store"),
                                     QStringLiteral("install"), QStringLiteral("verify"), QStringLiteral("status"), QStringLiteral("launch"),
                                     QStringLiteral("selftest"), QStringLiteral("folder"), QStringLiteral("login"), QStringLiteral("logout"),
                                     QStringLiteral("self-install"), QStringLiteral("self-uninstall"), QStringLiteral("self-status"),
                                     QStringLiteral("self-update"), QStringLiteral("self-check"), QStringLiteral("open")}));
    }

    // `tavern logout` removes only a login Tavern saved, in a
    // directory it recognises, and says what really happened.
    void logoutTouchesOnlyALoginTavernSaved()
    {
        const auto logout = [](const QString &dir) {
            QProcess tavern;
            tavern.start(QStringLiteral(TAVERN_BINARY), {QStringLiteral("logout"), QStringLiteral("--game-dir"), dir, QStringLiteral("--json")});
            tavern.waitForFinished(10000);
            return std::pair{tavern.exitCode(), parseObject(QString::fromUtf8(tavern.exitCode() == 0 ? tavern.readAllStandardOutput()
                                                                                                    : tavern.readAllStandardError()))};
        };
        const auto put = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        // A mistyped --game-dir with a file of that name: refused, kept.
        QTemporaryDir mine;
        QVERIFY(put(mine.filePath(QStringLiteral("notes.txt")), "mine\n"));
        for (const QByteArray &bytes : {QByteArray(32, 'x'), QByteArray(17, 'x')}) {
            QVERIFY(put(mine.filePath(QStringLiteral("token")), bytes));
            const auto [status, answer] = logout(mine.path());
            QCOMPARE(status, 1);
            QCOMPARE(answer.value(QStringLiteral("reason")).toString(), QStringLiteral("not-tavern"));
            QCOMPARE(answer.value(QStringLiteral("removed")).toBool(true), false);
            QFile kept(mine.filePath(QStringLiteral("token")));
            QVERIFY(kept.open(QIODevice::ReadOnly));
            QCOMPARE(kept.readAll(), bytes);
        }
        // A login directory holding a file that is not a token: refused, kept.
        QTemporaryDir login;
        QVERIFY(put(login.filePath(QStringLiteral("token")), QByteArray(32, 'x')));
        auto [status, answer] = logout(login.path());
        QCOMPARE(status, 1);
        QCOMPARE(answer.value(QStringLiteral("reason")).toString(), QStringLiteral("not-tavern"));
        QVERIFY(QFileInfo::exists(login.filePath(QStringLiteral("token"))));
        // Nothing saved: success, and it says nothing was removed.
        QVERIFY(QFile::remove(login.filePath(QStringLiteral("token"))));
        std::tie(status, answer) = logout(login.path());
        QCOMPARE(status, 0);
        QCOMPARE(answer.value(QStringLiteral("removed")).toBool(true), false);
        QCOMPARE(answer.value(QStringLiteral("tokenPresent")).toBool(true), false);
    }

    void everyCommandReportsErrorsAsJson_data()
    {
        QTest::addColumn<QStringList>("arguments");
        for (const char *command : {"plan", "store", "install", "verify", "status", "launch", "selftest", "folder", "self-check"})
            QTest::newRow(command) << QStringList{QString::fromLatin1(command), QStringLiteral("--no-such-option"), QStringLiteral("--json")};
        QTest::newRow("version") << QStringList{QStringLiteral("version"), QStringLiteral("now"), QStringLiteral("--json")};
        QTest::newRow("launch without a game") << QStringList{QStringLiteral("launch"), QStringLiteral("--check"), QStringLiteral("--game-dir"),
                                                              QStringLiteral("/nonexistent/hs"), QStringLiteral("--home"),
                                                              QStringLiteral("/nonexistent/home"), QStringLiteral("--json")};
        // No Tavern folder chosen yet, and no place named.
        QTest::newRow("status before a folder is chosen") << QStringList{QStringLiteral("status"), QStringLiteral("--json")};
        QTest::newRow("a folder that cannot be one") << QStringList{QStringLiteral("folder"), QStringLiteral("--set"), QStringLiteral("/"),
                                                                    QStringLiteral("--json")};
    }

    void everyCommandReportsErrorsAsJson()
    {
        QFETCH(QStringList, arguments);
        QProcess tavern;
        tavern.start(QStringLiteral(TAVERN_BINARY), arguments);
        QVERIFY(tavern.waitForFinished(10000));
        QCOMPARE(tavern.exitCode(), 1);
        QVERIFY(tavern.readAllStandardOutput().isEmpty());
        const QJsonObject error = parseObject(QString::fromUtf8(tavern.readAllStandardError()).trimmed());
        QVERIFY2(!error.value(QStringLiteral("error")).toString().isEmpty(), qPrintable(arguments.join(u' ')));
    }
};

QTEST_GUILESS_MAIN(CommandLineTests)
#include "tst_cli.moc"
