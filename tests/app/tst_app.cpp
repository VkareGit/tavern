// Tests of the window area: the Backend's decisions, the fake backend's
// scripts, the Omarchy theme and language, the catalogs, and the real QML
// driven with key and mouse events offscreen. With TAVERN_APP_SCREENSHOTS set
// to a directory, the layout test also saves one image per main state, per
// language and per accent there (tests/app/run does this).

#include "backend.h"
#include "fakebackend.h"
#include "theme.h"
#include "translator.h"
#include "window.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using tavern::app::Backend;
using tavern::app::FakeBackend;
using tavern::app::Theme;
using tavern::app::Translator;

namespace {

const QString sourceRoot = QStringLiteral(TAVERN_SOURCE_ROOT);

bool writeFile(const QString &path, const QByteArray &contents)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonObject readJson(const QString &path)
{
    return QJsonDocument::fromJson(readFile(path)).object();
}

// A fake hyprctl that answers with whatever the response file holds, so a
// test can change the rounding while the theme polls it.
QString fakeHyprctl(const QString &directory, int radius)
{
    const QString response = directory + "/hyprctl-response.json";
    const QString command = directory + "/hyprctl";
    writeFile(response, QByteArray("{\"int\":") + QByteArray::number(radius) + "}");
    writeFile(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

// The real window with everything it reads in a temporary directory: the
// theme, the language file and a fake backend.
class Fixture {
public:
    explicit Fixture(const QString &language = "en", const QString &accent = {}, int radius = -1)
    {
        const QString current = dir.path() + "/current";
        QDir().mkpath(current);
        if (!accent.isEmpty())
            writeFile(current + "/theme/colors.toml", "accent = \"" + accent.toUtf8() + "\"\n");
        writeFile(dir.path() + "/language", language.toUtf8() + "\n");
        theme = std::make_unique<Theme>(current, nullptr, radius >= 0 ? fakeHyprctl(dir.path(), radius) : QString());
        translator = std::make_unique<Translator>(dir.path() + "/language");
        QCoreApplication::installTranslator(translator.get());
        engine = std::make_unique<QQmlEngine>();
        tavern::app::prepareEngine(*engine, backend, *theme, *translator);
    }

    ~Fixture()
    {
        object.reset();
        engine.reset();
        QCoreApplication::removeTranslator(translator.get());
    }

    // Loads Main.qml and waits until the window is shown and active, so
    // application shortcuts fire.
    bool load()
    {
        QQmlComponent component(engine.get(), QUrl(tavern::app::mainQmlUrl));
        object.reset(component.create());
        window = qobject_cast<QQuickWindow *>(object.get());
        if (!window) {
            qWarning().noquote() << component.errorString();
            return false;
        }
        window->requestActivate();
        return QTest::qWaitForWindowExposed(window) && QTest::qWaitForWindowActive(window);
    }

    // Items a Repeater makes have no QObject parent, so findChild misses
    // them; the visual tree has everything, popups included (they live in
    // the window's overlay).
    QQuickItem *item(const char *name) const
    {
        if (auto *found = window->findChild<QQuickItem *>(name))
            return found;
        QList<QQuickItem *> pending{window->contentItem()};
        while (!pending.isEmpty()) {
            QQuickItem *next = pending.takeLast();
            if (next->objectName() == QLatin1String(name))
                return next;
            pending.append(next->childItems());
        }
        return nullptr;
    }
    QObject *object_(const char *name) const { return window->findChild<QObject *>(name); }
    QString text(const char *name) const
    {
        QQuickItem *found = item(name);
        return found ? found->property("text").toString() : QString("<no %1>").arg(name);
    }
    QString tr(const char *english) const
    {
        const QString translated = translator->translate("", english);
        return translated.isNull() ? QString(english) : translated;
    }
    bool shown(const char *name) const
    {
        QQuickItem *found = item(name);
        return found && found->isVisible();
    }
    bool popupOpen(const char *name) const
    {
        QObject *popup = object_(name);
        return popup && popup->property("opened").toBool();
    }
    // Closed and its exit transition over, so it no longer takes the pointer.
    bool popupGone(const char *name) const
    {
        QObject *popup = object_(name);
        return popup && !popup->property("visible").toBool();
    }
    void key(int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QTest::keyClick(window, Qt::Key(key), modifiers);
    }
    void click(const char *name)
    {
        QQuickItem *target = item(name);
        QVERIFY2(target, name);
        const QPointF centre = target->mapToScene(QPointF(target->width() / 2, target->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, centre.toPoint());
    }
    void settle() { QTest::qWait(60); }

    QTemporaryDir dir;
    std::unique_ptr<Theme> theme;
    std::unique_ptr<Translator> translator;
    FakeBackend backend;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> object;
    QQuickWindow *window = nullptr;
};

// Every visible text in the window: none may be cut short or reach past the
// window's edges, in any language.
void checkTextFits(QQuickWindow *window, const QString &where)
{
    QList<QQuickItem *> pending{window->contentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        if (!item->isVisible() || item->opacity() == 0)
            continue;
        pending.append(item->childItems());
        const QVariant truncated = item->property("truncated");
        if (!truncated.isValid() || item->property("text").toString().isEmpty())
            continue;
        const QString text = item->property("text").toString();
        QVERIFY2(!truncated.toBool(), qPrintable(where + ": cut short: " + text));
        const QRectF box = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        QVERIFY2(box.left() >= 0 && box.right() <= window->width() + 0.5 && box.top() >= 0 &&
                     box.bottom() <= window->height() + 0.5,
                 qPrintable(where + ": outside the window: " + text));
    }
}

QRectF sceneBox(QQuickItem *item)
{
    return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
}

} // namespace

class AppTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // Omarchy's locale registry is part of the desktop, not of the test;
        // without it Translator uses Qt's own locale for the code.
        qunsetenv("OMARCHY_PATH");
        QVERIFY(!qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"));
        QCOMPARE(QGuiApplication::platformName(), QString("offscreen"));
    }

    void init()
    {
        // Any warning from our QML (a broken binding, a missing property) fails
        // the test that caused it.
        QTest::failOnWarning(QRegularExpression("qrc:/tavern/"));
    }

    // ---- Backend: the decisions the window relies on

    void primaryActionFollowsState_data()
    {
        QTest::addColumn<QJsonObject>("state");
        QTest::addColumn<int>("primary");
        auto row = [](const char *name, QJsonObject state, Backend::Action action) {
            QTest::newRow(name) << state << int(action);
        };
        row("unknown", {{"install", "Unknown"}}, Backend::Action::None);
        row("not installed, logged out", {{"install", "NotInstalled"}}, Backend::Action::Install);
        row("installing", {{"install", "Installing"}}, Backend::Action::Cancel);
        row("verifying", {{"install", "Verifying"}, {"login", "LoggedIn"}}, Backend::Action::Cancel);
        row("update first, then login", {{"install", "UpdateAvailable"}}, Backend::Action::Update);
        row("installed, logged out", {{"install", "Installed"}}, Backend::Action::LogIn);
        row("logging in", {{"install", "Installed"}, {"login", "LoggingIn"}}, Backend::Action::Cancel);
        row("ready", {{"install", "Installed"}, {"login", "LoggedIn"}}, Backend::Action::Play);
        row("starting", {{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Starting"}}, Backend::Action::Stop);
        row("running", {{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Running"}}, Backend::Action::Stop);
        row("stopping", {{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Stopping"}}, Backend::Action::None);
    }

    void primaryActionFollowsState()
    {
        QFETCH(QJsonObject, state);
        QFETCH(int, primary);
        FakeBackend backend;
        QCOMPARE(backend.apply({{"set", state}}), QString());
        QCOMPARE(int(backend.primaryAction()), primary);
        // The main action is always one the state allows.
        if (primary != int(Backend::Action::None))
            QVERIFY(backend.allows(Backend::Action(primary)));
    }

    void runIgnoresWhatTheStateForbids()
    {
        FakeBackend backend;
        QCOMPARE(backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Running"}}}}),
                 QString());
        // Nothing may touch the game's files or the login under a running game.
        for (const auto action : {Backend::Action::Install, Backend::Action::Update, Backend::Action::Verify,
                                  Backend::Action::LogOut, Backend::Action::Play, Backend::Action::None})
            QVERIFY(!backend.run(action));
        QVERIFY(backend.calls().isEmpty());
        QVERIFY(backend.quitNeedsConfirmation());
        QVERIFY(backend.run(Backend::Action::Stop));
        QCOMPARE(backend.calls(), QStringList{"stop"});
    }

    void cancelPrefersTheInstallOverTheLogin()
    {
        FakeBackend backend;
        QCOMPARE(backend.apply({{"set", QJsonObject{{"install", "Installing"}, {"login", "LoggingIn"}}}}), QString());
        QVERIFY(backend.run(Backend::Action::Cancel));
        QCOMPARE(backend.apply({{"set", QJsonObject{{"install", "NotInstalled"}}}}), QString());
        QVERIFY(backend.run(Backend::Action::Cancel));
        QCOMPARE(backend.calls(), (QStringList{"cancelInstall", "cancelLogIn"}));
        QVERIFY(!backend.quitNeedsConfirmation());
    }

    void startingAnActionClearsTheLastError()
    {
        FakeBackend backend;
        QSignalSpy errors(&backend, &Backend::errorChanged);
        QCOMPARE(backend.apply({{"set", QJsonObject{{"install", "NotInstalled"}}},
                                {"error", QJsonObject{{"kind", "DiskFull"}, {"message", "12 GB needed, 3 GB free"}}}}),
                 QString());
        QCOMPARE(backend.errorKind(), Backend::ErrorKind::DiskFull);
        QVERIFY(backend.run(Backend::Action::Install));
        QCOMPARE(backend.errorKind(), Backend::ErrorKind::NoError);
        QVERIFY(backend.errorMessage().isEmpty());
        QCOMPARE(errors.count(), 2);
    }

    void progressFractionAndTimeLeft()
    {
        FakeBackend backend;
        QCOMPARE(backend.fraction(), -1.0);
        QCOMPARE(backend.secondsLeft(), -1.0);
        QCOMPARE(backend.apply({{"set", QJsonObject{{"filesDone", 25}, {"filesTotal", 100}}}}), QString());
        QCOMPARE(backend.fraction(), 0.25);
        QCOMPARE(backend.apply({{"set", QJsonObject{{"bytesDone", 2e9}, {"bytesTotal", 5e9}, {"bytesPerSecond", 2e7}}}}),
                 QString());
        QCOMPARE(backend.fraction(), 0.4);
        QCOMPARE(backend.secondsLeft(), 150.0);
        // Above 2^32 bytes nothing is lost on the way to QML's doubles.
        QCOMPARE(backend.bytesTotal(), 5e9);
    }

    // ---- FakeBackend: scripts

    void fakeRejectsBadScripts_data()
    {
        QTest::addColumn<QByteArray>("script");
        QTest::addColumn<QString>("problem");
        QTest::newRow("handler") << QByteArray(R"({"instal": []})") << "unknown handler \"instal\"";
        QTest::newRow("field") << QByteArray(R"({"start": [{"sett": {}}]})") << "start, step 1: unknown field \"sett\" in a step";
        QTest::newRow("enum") << QByteArray(R"({"start": [{"set": {"install": "Done"}}]})")
                              << "start, step 1: bad value for \"install\" in set";
        QTest::newRow("count") << QByteArray(R"({"install": [{}, {"set": {"bytesDone": -1}}]})")
                               << "install, step 2: bad value for \"bytesDone\" in set";
        QTest::newRow("ramp") << QByteArray(R"({"install": [{"ramp": {"ms": 10, "ticks": 0}}]})")
                              << "install, step 1: \"ramp\" needs whole \"ms\" and \"ticks\" (at least 1)";
        QTest::newRow("error kind") << QByteArray(R"({"play": [{"error": {"kind": "Oops", "message": ""}}]})")
                                    << "play, step 1: \"error\" needs a known \"kind\" and a \"message\"";
        QTest::newRow("stop") << QByteArray(R"({"cancelInstall": [{"stop": ["download"]}]})")
                              << "cancelInstall, step 1: \"stop\" names an unknown track \"download\"";
    }

    void fakeRejectsBadScripts()
    {
        QFETCH(QByteArray, script);
        QFETCH(QString, problem);
        QCOMPARE(FakeBackend::check(QJsonDocument::fromJson(script).object()), problem);
    }

    void fakePlaysTheScriptsInTheRepository()
    {
        for (const char *name : {"flow.json", "failing-install.json"}) {
            FakeBackend backend;
            QCOMPARE(backend.loadFile(sourceRoot + "/tests/app/scripts/" + QString(name)), QString());
        }
    }

    void fakeRampsAndFails()
    {
        FakeBackend backend;
        QCOMPARE(backend.loadFile(sourceRoot + "/tests/app/scripts/failing-install.json"), QString());
        backend.begin();
        QTRY_COMPARE(backend.installState(), Backend::InstallState::NotInstalled);
        QList<double> seen;
        connect(&backend, &Backend::progressChanged, &backend, [&] { seen.append(backend.bytesDone()); });
        QVERIFY(backend.run(Backend::Action::Install));
        QTRY_COMPARE(backend.errorKind(), Backend::ErrorKind::Network);
        QVERIFY(backend.errorMessage().contains("level3.blizzard.com"));
        QCOMPARE(backend.installState(), Backend::InstallState::NotInstalled);
        // Four ticks up to 40 %, each further than the last, then reset.
        QVERIFY2(seen.contains(2120000000.0), qPrintable(QString::number(seen.size())));
        QVERIFY(std::is_sorted(seen.begin(), seen.begin() + seen.indexOf(2120000000.0) + 1));
        QVERIFY(backend.idle());
    }

    void fakeCancelEndsTheRamp()
    {
        FakeBackend backend;
        QCOMPARE(backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        backend.begin();
        QTRY_COMPARE(backend.installState(), Backend::InstallState::NotInstalled);
        QVERIFY(backend.run(Backend::Action::Install));
        QTRY_VERIFY(backend.fraction() > 0.1);
        QVERIFY(backend.run(Backend::Action::Cancel));
        QTRY_COMPARE(backend.installState(), Backend::InstallState::NotInstalled);
        QTest::qWait(400);
        // The rest of the ramp never ran, so the install never finished.
        QCOMPARE(backend.installState(), Backend::InstallState::NotInstalled);
        QCOMPARE(backend.fraction(), -1.0);
        QVERIFY(backend.idle());
    }

    // ---- Theme

    void themeFallsBackWithoutOmarchy()
    {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QString("black"));
        // No hyprctl (as outside Hyprland): sharp corners, like Omarchy's
        // default, and no process is started.
        QCOMPARE(theme.radius(), 0);
    }

    void themeFollowsTheAccentLive()
    {
        QTemporaryDir dir;
        QVERIFY(writeFile(dir.path() + "/theme/colors.toml", "accent = \"#112233\"\n"));
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.accentForeground(), QString("white"));
        // A theme switch replaces the directory the file is in.
        QVERIFY(QDir(dir.path() + "/theme").removeRecursively());
        QVERIFY(writeFile(dir.path() + "/theme/colors.toml", "accent = '#7aa2f7'\n"));
        QTRY_COMPARE(theme.accent(), QString("#7aa2f7"));
        QCOMPARE(theme.accentForeground(), QString("black"));
    }

    void themeFollowsHyprlandRounding()
    {
        QTemporaryDir dir;
        const QString command = fakeHyprctl(dir.path(), 0);
        Theme theme(dir.path(), nullptr, command);
        QCOMPARE(theme.radius(), 0);
        QVERIFY(writeFile(dir.path() + "/hyprctl-response.json", "{\"int\":6}"));
        QTRY_COMPARE_WITH_TIMEOUT(theme.radius(), 6, 3000);
        // A broken answer keeps the last good value.
        QVERIFY(writeFile(dir.path() + "/hyprctl-response.json", "not json"));
        QTest::qWait(1300);
        QCOMPARE(theme.radius(), 6);
    }

    void themeSurvivesAMissingHyprctl()
    {
        QTemporaryDir dir;
        Theme theme(dir.path(), nullptr, dir.path() + "/no-such-hyprctl");
        QTest::qWait(1200);
        QCOMPARE(theme.radius(), 0);
    }

    // ---- Translator and catalogs

    void translatorFallsBackToEnglish()
    {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("", "Play").isNull());
        QCOMPARE(translator.translate("", "%1 of %Ln files", nullptr, 1), QString("%1 of %Ln file"));
    }

    void translatorFollowsTheLanguageLive()
    {
        QTemporaryDir dir;
        QVERIFY(writeFile(dir.path() + "/language", "en\n"));
        Translator translator(dir.path() + "/language");
        QSignalSpy changed(&translator, &Translator::changed);
        const QString polish = QJsonDocument::fromJson(readFile(":/tavern/app/i18n/pl.json")).object().value("Play").toString();
        QVERIFY(!polish.isEmpty());
        // omarchy-language replaces the file rather than writing into it.
        QVERIFY(QFile::remove(dir.path() + "/language"));
        QVERIFY(writeFile(dir.path() + "/language", "pl\n"));
        QTRY_COMPARE(translator.language(), QString("pl"));
        QCOMPARE(translator.translate("", "Play"), polish);
        QCOMPARE(QLocale().language(), QLocale::Polish);
        QCOMPARE(QLocale().toString(12034), QString("12 034"));
        QCOMPARE(changed.count(), 1);
    }

    void polishPluralForms()
    {
        QTemporaryDir dir;
        QVERIFY(writeFile(dir.path() + "/language", "pl\n"));
        Translator translator(dir.path() + "/language");
        const QJsonObject forms =
            QJsonDocument::fromJson(readFile(":/tavern/app/i18n/pl.json")).object().value("%1 of %Ln files").toObject();
        QCOMPARE(translator.translate("", "%1 of %Ln files", nullptr, 1), forms.value("one").toString());
        QCOMPARE(translator.translate("", "%1 of %Ln files", nullptr, 22), forms.value("few").toString());
        QCOMPARE(translator.translate("", "%1 of %Ln files", nullptr, 12), forms.value("many").toString());
        QCOMPARE(translator.translate("", "%1 of %Ln files", nullptr, 12034), forms.value("many").toString());
    }

    void polishCatalogCoversEveryString()
    {
        // Every qsTr() in the compiled-in QML has a Polish entry, nothing in
        // the catalog is left over, and each translation keeps the
        // placeholders of its English text.
        // (An ordinary literal: moc misreads this pattern as a raw string.)
        static const QRegularExpression call("qsTr\\(\"((?:[^\"\\\\]|\\\\.)*)\"");
        static const QRegularExpression placeholder("%L?n|%\\d");
        QSet<QString> used;
        QDirIterator files(":/tavern/app/qml", {"*.qml"});
        while (files.hasNext()) {
            const QString source = QString::fromUtf8(readFile(files.next()));
            for (auto match = call.globalMatch(source); match.hasNext();)
                used.insert(match.next().captured(1).replace("\\\"", "\"").replace("\\'", "'"));
        }
        QVERIFY(used.size() > 50);
        const QJsonObject polish = QJsonDocument::fromJson(readFile(":/tavern/app/i18n/pl.json")).object();
        auto tokens = [](const QString &text) {
            QStringList list;
            for (auto match = placeholder.globalMatch(text); match.hasNext();)
                list.append(match.next().captured(0));
            list.sort();
            return list;
        };
        for (const QString &english : used) {
            QVERIFY2(polish.contains(english), qPrintable("no Polish for: " + english));
            const QJsonValue value = polish.value(english);
            QStringList forms;
            if (value.isObject()) {
                for (const char *category : {"one", "few", "many", "other"})
                    QVERIFY2(value.toObject().contains(category), qPrintable("plural form missing: " + english));
                for (const QJsonValue form : value.toObject())
                    forms.append(form.toString());
            } else {
                forms.append(value.toString());
            }
            for (const QString &form : forms)
                QVERIFY2(tokens(form) == tokens(english), qPrintable("placeholders differ: " + english));
        }
        for (const QString &key : polish.keys())
            QVERIFY2(used.contains(key), qPrintable("not used by the QML: " + key));
    }

    void noPolishOutsideTheTranslation()
    {
        // Polish letters are an easy signature of Polish text; they may appear
        // only in the translation file.
        // Escaped, so this file itself stays free of Polish letters.
        static const QRegularExpression polishLetters("[\\x{0105}\\x{0107}\\x{0119}\\x{0142}\\x{0144}\\x{00f3}\\x{015b}\\x{017a}\\x{017c}"
                                                      "\\x{0104}\\x{0106}\\x{0118}\\x{0141}\\x{0143}\\x{00d3}\\x{015a}\\x{0179}\\x{017b}]");
        int checked = 0;
        for (const QString &area : {QString("/src/app"), QString("/tests/app")}) {
            QDirIterator files(sourceRoot + area, QDir::Files, QDirIterator::Subdirectories);
            while (files.hasNext()) {
                const QString path = files.next();
                if (path.endsWith("/src/app/i18n/pl.json"))
                    continue;
                ++checked;
                const QString text = QString::fromUtf8(readFile(path));
                QVERIFY2(!polishLetters.match(text).hasMatch(), qPrintable("Polish text in " + path));
            }
        }
        QVERIFY(checked > 20);
    }

    void markMatchesTheIcon()
    {
        // The window draws the icon's shapes itself (to follow the accent), so
        // both must keep the same paths.
        const QString svg = QString::fromUtf8(readFile(":/tavern/app/icons/tavern.svg"));
        const QString mark = QString::fromUtf8(readFile(":/tavern/app/qml/AppMark.qml"));
        static const QRegularExpression path("\\bd=\"([^\"]+)\"");
        int paths = 0;
        for (auto match = path.globalMatch(svg); match.hasNext(); ++paths)
            QVERIFY(mark.contains("path: \"" + match.next().captured(1) + "\""));
        QCOMPARE(paths, 4);
    }

    // ---- The window, driven like a user would

    void keyboardTakesItFromNothingToPlaying()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        fixture.backend.begin();
        QVERIFY(fixture.load());
        QSignalSpy quit(fixture.engine.get(), &QQmlEngine::quit);

        QTRY_COMPARE(fixture.text("primaryButton"), QString("Install"));
        QTRY_VERIFY(fixture.item("primaryButton")->hasActiveFocus());
        QCOMPARE(fixture.text("headline"), QString("Hearthstone is not installed"));
        fixture.key(Qt::Key_Space);
        // One press, one install: the focused button and the shortcut do not
        // both fire.
        QCOMPARE(fixture.backend.calls(), QStringList{"install"});
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Cancel"));
        QTRY_VERIFY(fixture.shown("progress"));
        QTRY_VERIFY(fixture.text("progressPercent") != "0%");
        // The secondary row offers the login while the install runs.
        QVERIFY(fixture.shown("secondaryL"));

        QTRY_COMPARE(fixture.text("primaryButton"), QString("Log in"));
        QVERIFY(!fixture.shown("progress"));
        QTRY_VERIFY(fixture.item("primaryButton")->hasActiveFocus());
        fixture.key(Qt::Key_Return);
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Cancel"));
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));
        QCOMPARE(fixture.text("headline"), QString("Ready to play"));

        fixture.key(Qt::Key_P);
        QTRY_COMPARE(fixture.text("headline"), QString("Hearthstone is running"));
        QCOMPARE(fixture.text("primaryButton"), QString("Stop"));
        // Quitting under a running game asks first; Esc stays.
        fixture.key(Qt::Key_Q);
        QTRY_VERIFY(fixture.popupOpen("quitDialog"));
        QCOMPARE(quit.count(), 0);
        QVERIFY(fixture.text("quitBody").contains("running"));
        fixture.key(Qt::Key_Escape);
        QTRY_VERIFY(!fixture.popupOpen("quitDialog"));
        QCOMPARE(quit.count(), 0);

        fixture.key(Qt::Key_S);
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));
        // With nothing running, Q quits at once.
        fixture.key(Qt::Key_Q);
        QCOMPARE(quit.count(), 1);
        QCOMPARE(fixture.backend.calls(), (QStringList{"install", "logIn", "play", "stop"}));
    }

    void everyActionHasItsKey()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "NotInstalled"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_I);
        QTRY_COMPARE(fixture.backend.installState(), Backend::InstallState::Installing);
        fixture.key(Qt::Key_L);
        QTRY_COMPARE(fixture.backend.loginState(), Backend::LoginState::LoggingIn);
        fixture.key(Qt::Key_C); // the install first
        QTRY_COMPARE(fixture.backend.installState(), Backend::InstallState::NotInstalled);
        QTRY_COMPARE(fixture.backend.loginState(), Backend::LoginState::LoggedIn);
        fixture.key(Qt::Key_I);
        QTRY_COMPARE(fixture.backend.installState(), Backend::InstallState::Installed);
        fixture.key(Qt::Key_V);
        QTRY_COMPARE(fixture.backend.installState(), Backend::InstallState::Verifying);
        QTRY_COMPARE(fixture.backend.installState(), Backend::InstallState::Installed);
        fixture.key(Qt::Key_L, Qt::ShiftModifier);
        QTRY_COMPARE(fixture.backend.loginState(), Backend::LoginState::LoggedOut);
        // Keys for actions the state does not allow do nothing.
        fixture.key(Qt::Key_P);
        fixture.key(Qt::Key_S);
        fixture.settle();
        QCOMPARE(fixture.backend.calls(), (QStringList{"install", "logIn", "cancelInstall", "install", "verify", "logOut"}));
    }

    void mouseAndFocusReachTheSecondaryActions()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"},
                                                             {"installedVersion", "37.0.2.256589"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QTRY_VERIFY(fixture.item("primaryButton")->hasActiveFocus());
        QVERIFY(fixture.shown("secondaryV"));
        QVERIFY(fixture.shown("secondaryShiftL"));
        QVERIFY(!fixture.shown("secondaryL"));

        // Tab moves the focus off the main action; Space then presses the
        // focused button, not the main one.
        fixture.key(Qt::Key_Tab);
        QTRY_VERIFY(!fixture.item("primaryButton")->hasActiveFocus());
        QQuickItem *focused = fixture.window->activeFocusItem();
        QVERIFY(focused && focused->property("isActionButton").toBool());
        fixture.item("secondaryV")->forceActiveFocus(Qt::TabFocusReason);
        fixture.key(Qt::Key_Space);
        QCOMPARE(fixture.backend.calls(), QStringList{"verify"});
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));

        fixture.click("primaryButton");
        QCOMPARE(fixture.backend.calls(), (QStringList{"verify", "play"}));
    }

    void shortcutListOpensAndCloses()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY(fixture.popupOpen("shortcutOverlay"));
        // While the list is open, action keys do nothing.
        fixture.key(Qt::Key_P);
        fixture.key(Qt::Key_Q);
        fixture.key(Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY(!fixture.popupOpen("shortcutOverlay"));
        fixture.key(Qt::Key_Question);
        QTRY_VERIFY(fixture.popupOpen("shortcutOverlay"));
        fixture.key(Qt::Key_Escape);
        QTRY_VERIFY(fixture.popupGone("shortcutOverlay"));
        QVERIFY(fixture.backend.calls().isEmpty());
        fixture.click("shortcutsButton");
        QTRY_VERIFY(fixture.popupOpen("shortcutOverlay"));
    }

    void quitDuringAnInstallAsksAndCanConfirm()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installing"}}}}), QString());
        QVERIFY(fixture.load());
        QSignalSpy quit(fixture.engine.get(), &QQmlEngine::quit);
        fixture.click("quitButton");
        QTRY_VERIFY(fixture.popupOpen("quitDialog"));
        QCOMPARE(fixture.text("quitBody"), QString("Tavern is installing the game. Quitting stops the install."));
        fixture.key(Qt::Key_Return);
        QCOMPARE(quit.count(), 1);
        // The compositor's close button asks the same question; after a
        // confirmed quit it no longer does.
        Fixture second;
        QCOMPARE(second.backend.apply({{"set", QJsonObject{{"install", "Verifying"}}}}), QString());
        QVERIFY(second.load());
        QVERIFY(!second.window->close());
        QTRY_VERIFY(second.popupOpen("quitDialog"));
        QVERIFY(second.window->isVisible());
    }

    void errorIsShownAndDismissed()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/failing-install.json"), QString());
        fixture.backend.begin();
        QVERIFY(fixture.load());
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Install"));
        QVERIFY(!fixture.shown("errorPanel"));
        fixture.key(Qt::Key_Space);
        QTRY_VERIFY(fixture.shown("errorPanel"));
        QCOMPARE(fixture.text("errorTitle"), QString("Tavern could not reach Blizzard's servers."));
        QVERIFY(fixture.text("errorMessage").contains("level3.blizzard.com"));
        QCOMPARE(fixture.text("errorAdvice"), QString("Check the internet connection, then try again."));
        // The install is offered again as the way to retry.
        QCOMPARE(fixture.text("primaryButton"), QString("Install"));
        fixture.key(Qt::Key_Escape);
        QTRY_VERIFY(!fixture.shown("errorPanel"));
        QCOMPARE(fixture.backend.calls(), QStringList{"install"});
    }

    void languageAndAccentFollowLive()
    {
        Fixture fixture("en", "#FFD60A");
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installing"}, {"bytesDone", 2.12e9},
                                                             {"bytesTotal", 5.3e9}, {"filesDone", 4812},
                                                             {"filesTotal", 12034}, {"bytesPerSecond", 1.84e7}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.text("primaryButton"), QString("Cancel"));
        QCOMPARE(fixture.text("progressFirstLine"), QString("2.1 GB of 5.3 GB at 18.4 MB/s"));
        // 3.18 GB left at 18.4 MB/s is 173 s, shown as whole minutes.
        QCOMPARE(fixture.text("progressSecondLine"), QString("4,812 of 12,034 files  \u00b7  3 min left"));

        QVERIFY(QFile::remove(fixture.dir.path() + "/language"));
        QVERIFY(writeFile(fixture.dir.path() + "/language", "pl\n"));
        QTRY_COMPARE(fixture.translator->language(), QString("pl"));
        QTRY_COMPARE(fixture.text("primaryButton"), fixture.tr("Cancel"));
        QVERIFY(fixture.text("primaryButton") != "Cancel");
        // Sizes and counts take the Polish separators.
        QCOMPARE(fixture.text("progressFirstLine"),
                 fixture.tr("%1 at %2/s").arg(fixture.tr("%1 of %2").arg("2,1 GB", "5,3 GB"), "18,4 MB"));
        QVERIFY(fixture.text("progressSecondLine").contains(QString("12 034")));

        QQuickItem *fill = fixture.item("primaryFill");
        QVERIFY(fill);
        QCOMPARE(fill->property("color").value<QColor>(), QColor("#FFD60A"));
        QVERIFY(writeFile(fixture.dir.path() + "/current/theme/colors.toml", "accent = \"#7aa2f7\"\n"));
        QTRY_COMPARE(fill->property("color").value<QColor>(), QColor("#7aa2f7"));
    }

    void rightToLeftMirrorsTheWindow()
    {
        Fixture fixture("ar");
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"},
                                                             {"installedVersion", "37.0.2.256589"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(QGuiApplication::layoutDirection(), Qt::RightToLeft);
        // The shortcuts button sits at the right in English, so at the left
        // here, and the main button at the right.
        QTRY_VERIFY(sceneBox(fixture.item("shortcutsButton")).right() < fixture.window->width() / 2);
        QVERIFY(sceneBox(fixture.item("primaryButton")).left() > fixture.window->width() / 2);
        fixture.settle();
        saveShot(fixture, "ar-default-ready");
    }

    // ---- Every main state in two languages and two accents: nothing is cut
    // short, nothing runs into the footer, and the images are saved for the
    // report when TAVERN_APP_SCREENSHOTS names a directory.

    void layoutOfEveryState_data()
    {
        QTest::addColumn<QString>("language");
        QTest::addColumn<QString>("accent");
        QTest::addColumn<int>("radius");
        QTest::addColumn<QString>("tag");
        QTest::addColumn<bool>("smallest");
        QTest::newRow("en default") << "en" << QString() << -1 << "en-default" << false;
        QTest::newRow("en alternate") << "en" << "#7aa2f7" << 8 << "en-alternate" << false;
        QTest::newRow("pl default") << "pl" << QString() << -1 << "pl-default" << false;
        QTest::newRow("pl alternate") << "pl" << "#7aa2f7" << 8 << "pl-alternate" << false;
        // The longest language at the smallest size the window allows; checked,
        // not saved.
        QTest::newRow("pl smallest") << "pl" << QString() << -1 << "pl-smallest" << true;
    }

    void layoutOfEveryState()
    {
        QFETCH(QString, language);
        QFETCH(QString, accent);
        QFETCH(int, radius);
        QFETCH(QString, tag);
        QFETCH(bool, smallest);
        const QJsonArray states = readJson(sourceRoot + "/tests/app/states.json").value("states").toArray();
        QCOMPARE(states.size(), 9);

        Fixture fixture(language, accent, radius);
        QVERIFY(fixture.load());
        if (radius >= 0)
            QTRY_COMPARE_WITH_TIMEOUT(fixture.theme->radius(), radius, 3000);
        QCOMPARE(fixture.theme->accent(), accent.isEmpty() ? QString("#FFD60A") : accent);
        if (smallest) {
            fixture.window->resize(fixture.window->minimumSize());
            QTRY_COMPARE(fixture.window->size(), QSize(600, 540));
        } else {
            QCOMPARE(fixture.window->size(), QSize(800, 540));
        }

        for (const QJsonValue value : states) {
            const QJsonObject state = value.toObject();
            const QString name = state.value("name").toString();
            fixture.backend.dismissError();
            QJsonObject set = state.value("set").toObject();
            for (const char *key : {"bytesDone", "bytesTotal", "filesDone", "filesTotal", "bytesPerSecond"})
                if (!set.contains(key))
                    set.insert(key, 0);
            QJsonObject step{{"set", set}};
            if (state.contains("error"))
                step.insert("error", state.value("error"));
            QCOMPARE(fixture.backend.apply(step), QString());

            const QString popup = state.value("popup").toString();
            if (popup == "quit")
                fixture.key(Qt::Key_Q);
            else if (popup == "shortcuts")
                fixture.key(Qt::Key_Question);
            if (!popup.isEmpty())
                QTRY_VERIFY(fixture.popupOpen(popup == "quit" ? "quitDialog" : "shortcutOverlay"));
            fixture.settle();

            const QString where = tag + "-" + name;
            checkTextFits(fixture.window, where);
            if (QQuickItem *button = fixture.item("primaryButton"); button->isVisible() && popup.isEmpty())
                QVERIFY2(button->hasActiveFocus(), qPrintable(where + ": the main action has no focus"));
            const QRectF status = sceneBox(fixture.item("loginStatus"));
            const QRectF footer = sceneBox(fixture.item("quitButton"));
            QVERIFY2(status.bottom() + 8 <= footer.top(), qPrintable(where + ": the content runs into the footer"));
            if (!smallest)
                saveShot(fixture, where);

            if (!popup.isEmpty()) {
                fixture.key(popup == "quit" ? Qt::Key_Escape : Qt::Key_Question);
                QTRY_VERIFY(fixture.popupGone(popup == "quit" ? "quitDialog" : "shortcutOverlay"));
            }
        }
        QVERIFY(fixture.backend.calls().isEmpty());
    }

private:
    static void saveShot(Fixture &fixture, const QString &name)
    {
        const QString directory = qEnvironmentVariable("TAVERN_APP_SCREENSHOTS");
        if (directory.isEmpty())
            return;
        QDir().mkpath(directory);
        const QImage image = fixture.window->grabWindow();
        QVERIFY2(!image.isNull(), qPrintable(name));
        QVERIFY2(image.save(directory + "/" + name + ".png"), qPrintable(name));
    }
};

// The window under test must never reach the desktop it is started from:
// bin/test runs every binary from the developer's shell, where the platform is
// Wayland and a GTK platform theme is set (it aborts without a display, and
// could talk to the session with one). So the binary sets its own platform,
// renderer and plugins before the application exists, whatever the caller
// exported.
int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qunsetenv("QT_STYLE_OVERRIDE");
    qunsetenv("QT_IM_MODULE");
    QGuiApplication app(argc, argv);
    AppTests tests;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_app.moc"
