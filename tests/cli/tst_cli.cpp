// The command line's contract: what each command prints, the exit status, and
// that errors go to standard error, as text or as JSON.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

#include "commandline.h"
#include "version.h"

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

private slots:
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
};

QTEST_GUILESS_MAIN(CommandLineTests)
#include "tst_cli.moc"
