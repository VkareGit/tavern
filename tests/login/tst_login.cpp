// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the login area: the address policy, the callback
// shape record, the callback channel, and LoginController with LoginView in
// a real Qt WebEngine view, offscreen, against FakeSite on the loopback
// interface. No real account and no real Battle.net page is used, except in
// realLoginPageRenders, which only runs with TAVERN_LOGIN_REAL=1 and types
// nothing.
//
// The whole run happens inside one throwaway directory (TAVERN_LOGIN_TEST_ROOT,
// set by tests/login/run, or a new one under /tmp): HOME, every XDG
// directory, TMPDIR and the runtime directory point into it before Qt
// WebEngine starts, so cleanupTestCase can prove that the web sessions left
// nothing on disk. The system browser is never started: QDesktopServices
// hands every http(s) address to a recorder, and xdg-mime is a fake script.
//
// The binary is also its own `tavern login --callback URI` stand-in: with
// TAVERN_LOGIN_HELPER=1 it runs the command's code (callbackchannel.h)
// instead of the tests; and its own `tavern login --dbus-activated`: run
// with those two arguments (by a private D-Bus daemon the tests start, from
// a service file of their own) it serves the login's D-Bus name
// (dbusactivation.h). The session bus of whoever runs the tests is never
// used: main() removes its address before anything starts.

#include "appimageentry.h"
#include "callbackchannel.h"
#include "callbackshape.h"
#include "dbusactivation.h"
#include "fakesite.h"
#include "gameprofile.h"
#include "logincallback.h"
#include "logincontroller.h"
#include "loginmodule.h"
#include "loginpolicy.h"
#include "loginstatus.h"
#include "pagestyle.h"
#include "tokencipher.h"
#include "tokenfile.h"
#include "tokenplace.h"

#include <QDesktopServices>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusConnectionInterface>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusPendingCall>

#include <openssl/evp.h>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::login::testing {
// src/login/callbackchannel.cpp: called at a named moment of listen().
extern std::function<void(QStringView)> listenerCheckpoint;
} // namespace tavern::login::testing

using namespace tavern;
using LC = login::LoginController;

namespace {

const int webTimeout = qEnvironmentVariableIntValue("TAVERN_LOGIN_WEB_TIMEOUT") > 0 ? qEnvironmentVariableIntValue("TAVERN_LOGIN_WEB_TIMEOUT") : 30000;
const char *const testUser = "fixture-11";

QString testRoot()
{
    return qEnvironmentVariable("TAVERN_LOGIN_TEST_ROOT");
}

// The token file decrypted with the key of testUser (src/game/tokencipher.h), or an
// empty array when it does not decrypt.
QByteArray decryptTokenFile(const QString &gameDirectory)
{
    QFile file(game::tokenFilePath(gameDirectory));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray cipher = file.readAll();
    auto key = game::tokenKey(QString::fromLatin1(testUser));
    if (!key.ok())
        return {};
    const unsigned char iv[16] = {};
    QByteArray plain(cipher.size() + 16, '\0');
    int length = 0;
    int last = 0;
    EVP_CIPHER_CTX *context = EVP_CIPHER_CTX_new();
    bool ok = EVP_DecryptInit_ex(context, EVP_aes_128_cbc(), nullptr, key.value().bytes().data(), iv) == 1
           && EVP_DecryptUpdate(context, reinterpret_cast<unsigned char *>(plain.data()), &length,
                                reinterpret_cast<const unsigned char *>(cipher.constData()), static_cast<int>(cipher.size()))
                  == 1
           && EVP_DecryptFinal_ex(context, reinterpret_cast<unsigned char *>(plain.data()) + length, &last) == 1;
    EVP_CIPHER_CTX_free(context);
    return ok ? plain.first(length + last) : QByteArray();
}

class UrlRecorder : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls.append(url); }
};

// A translator for the area's own catalog, as src/app's Translator reads it
// (a flat JSON object from the English text to its translation).
class CatalogTranslator : public QTranslator {
public:
    explicit CatalogTranslator(const QString &path)
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object();
            for (auto it = object.begin(); it != object.end(); ++it)
                m_strings.insert(it.key(), it.value().toString());
        }
    }
    bool isEmpty() const override { return m_strings.isEmpty(); }
    QString translate(const char *, const char *source, const char *, int) const override
    {
        return m_strings.value(QString::fromUtf8(source));
    }

private:
    QHash<QString, QString> m_strings;
};

// A D-Bus daemon of the tests' own: its configuration and
// service directory under `directory`, nothing of the system's session
// configuration, and a service file that starts `exec` for the login's
// name. Whatever the daemon and the services it starts print is passed on
// to this test's output, so tests/login/run searches it for tokens too.
class PrivateBus {
public:
    ~PrivateBus()
    {
        if (!m_connection.isEmpty())
            QDBusConnection::disconnectFromBus(m_connection);
        if (m_daemon.state() != QProcess::NotRunning) {
            m_daemon.terminate();
            m_daemon.waitForFinished(5000);
        }
        const QByteArray rest = m_daemon.readAllStandardOutput() + m_daemon.readAllStandardError();
        if (!rest.isEmpty())
            std::cerr << "[private bus] " << rest.toStdString() << std::endl;
    }

    // `serviceDir`: the bus looks for services there and nothing is written
    // into it (the test writes, or lets Tavern write, the file); otherwise
    // DIRECTORY/services with a service file that runs `exec`.
    bool start(const QString &directory, const QString &exec, QString *error, const QString &serviceDir = {})
    {
        const QString services = serviceDir.isEmpty() ? directory + QStringLiteral("/services") : serviceDir;
        QDir().mkpath(directory);
        QDir().mkpath(services);
        const QString socket = directory + QStringLiteral("/bus");
        QFile::remove(socket);
        if (QFile::encodeName(socket).size() >= 100) {
            *error = QStringLiteral("the bus socket's path is too long: ") + socket;
            return false;
        }
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        const QString config = directory + QStringLiteral("/bus.conf");
        if ((serviceDir.isEmpty()
             && !write(services + QStringLiteral("/") + QLatin1String(login::loginServiceName) + QStringLiteral(".service"),
                       "[D-BUS Service]\nName=" + QByteArray(login::loginServiceName) + "\nExec=" + exec.toUtf8() + "\n"))
            || !write(config, "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\"\n"
                              " \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
                              "<busconfig>\n  <type>session</type>\n  <listen>unix:path=" + QFile::encodeName(socket) + "</listen>\n"
                              "  <servicedir>" + QFile::encodeName(services) + "</servicedir>\n  <auth>EXTERNAL</auth>\n"
                              "  <policy context=\"default\">\n    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
                              "    <allow eavesdrop=\"true\"/>\n    <allow own=\"*\"/>\n  </policy>\n</busconfig>\n")) {
            *error = QStringLiteral("cannot write the bus configuration in ") + directory;
            return false;
        }
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"DBUS_SESSION_BUS_ADDRESS", "DBUS_STARTER_ADDRESS", "DBUS_STARTER_BUS_TYPE"})
            environment.remove(QString::fromLatin1(name));
        m_daemon.setProcessEnvironment(environment);
        m_daemon.start(QStringLiteral("dbus-daemon"),
                       {QStringLiteral("--config-file=") + config, QStringLiteral("--nofork"), QStringLiteral("--print-address=1")});
        if (!m_daemon.waitForStarted(5000)) {
            *error = QStringLiteral("dbus-daemon did not start: ") + m_daemon.errorString();
            return false;
        }
        QByteArray line;
        for (int waited = 0; !line.contains('\n') && waited < 10000; waited += 20) {
            m_daemon.waitForReadyRead(20);
            line += m_daemon.readAllStandardOutput();
        }
        address = QString::fromUtf8(line.trimmed());
        if (address.isEmpty()) {
            *error = QStringLiteral("dbus-daemon printed no address: ") + QString::fromUtf8(m_daemon.readAllStandardError());
            return false;
        }
        m_connection = QStringLiteral("tavern-test-bus");
        connection = QDBusConnection::connectToBus(address, m_connection);
        if (!connection.isConnected()) {
            *error = QStringLiteral("cannot connect to the private bus: ") + connection.lastError().message();
            return false;
        }
        return true;
    }

    // Sends Open(uris, {}) to the login's name and turns the event loop
    // until the answer comes (the window in this process answers the
    // activated service over the callback socket meanwhile).
    QDBusPendingCall open(const QStringList &uris)
    {
        QDBusMessage call = QDBusMessage::createMethodCall(QString::fromLatin1(login::loginServiceName), QString::fromLatin1(login::loginObjectPath),
                                                           QString::fromLatin1(login::applicationInterface), QStringLiteral("Open"));
        call << uris << QVariantMap();
        QDBusPendingCall pending = connection.asyncCall(call, 30000);
        for (int waited = 0; !pending.isFinished() && waited < 35000; waited += 20)
            QTest::qWait(20);
        return pending;
    }

    QString address;
    QDBusConnection connection{QString()};

private:
    QProcess m_daemon;
    QString m_connection;
};

} // namespace

class TestLogin : public QObject {
    Q_OBJECT

    test::FakeSite m_site;
    UrlRecorder m_browser;
    QString m_root;
    int m_counter = 0;
    QString m_fakeMime;
    QString m_mimeFile;
    QStringList m_shapeRecords;

    QString newGameDirectory()
    {
        const QString directory = m_root + QStringLiteral("/games/%1").arg(++m_counter);
        QDir().mkpath(directory);
        return directory;
    }

    game::GameProfile profileFor(const QString &gameDirectory)
    {
        auto user = game::gameUserFrom(QByteArray(testUser), std::nullopt);
        if (!user.ok())
            qFatal("no test user");
        auto profile = game::makeGameProfile(gameDirectory, m_root + QStringLiteral("/gamehome"), user.value());
        if (!profile.ok())
            qFatal("no test profile");
        return profile.value();
    }

    LC::Options optionsFor(const QString &variant)
    {
        LC::Options options;
        options.policy.loginUrl = QUrl(m_site.url(QStringLiteral("battle"), QLatin1Char('/') + variant));
        options.policy.siteDomains = {QStringLiteral("battle.localhost")};
        options.policy.identityProviderDomains = {QStringLiteral("idp.localhost")};
        options.policy.accountHost = QStringLiteral("account.battle.localhost");
        options.policy.requireHttps = false;
        options.shapeRecordPath = m_root + QStringLiteral("/state/tavern/login-callback-shape-%1.json").arg(m_counter + 1);
        m_shapeRecords.append(options.shapeRecordPath);
        options.xdgMime = m_fakeMime;
        return options;
    }

    struct Harness {
        std::unique_ptr<LC> controller;
        std::unique_ptr<QQuickView> view;
        QString gameDirectory;
        QString shapeRecord;
        ~Harness()
        {
            // The view (and with it the web view and its profile) goes
            // before the controller it calls.
            view.reset();
            controller.reset();
        }
    };

    std::unique_ptr<Harness> makeHarness(const QString &variant, bool withView = true, const std::function<void(LC::Options &)> &adjust = {})
    {
        auto harness = std::make_unique<Harness>();
        LC::Options options = optionsFor(variant);
        if (adjust)
            adjust(options);
        harness->shapeRecord = options.shapeRecordPath;
        harness->controller = std::make_unique<LC>(options);
        harness->gameDirectory = newGameDirectory();
        harness->controller->setProfile(profileFor(harness->gameDirectory));
        if (withView) {
            harness->view = std::make_unique<QQuickView>();
            harness->view->setResizeMode(QQuickView::SizeRootObjectToView);
            harness->view->setColor(QColor("#0e0e10"));
            harness->view->setInitialProperties({{"controller", QVariant::fromValue(harness->controller.get())}});
            harness->view->setSource(QUrl(QString::fromLatin1(login::loginViewUrl)));
            if (harness->view->status() != QQuickView::Ready)
                qFatal("LoginView.qml did not load");
            harness->view->resize(960, 640);
            harness->view->show();
        }
        return harness;
    }

    QQuickItem *item(Harness &harness, const char *name)
    {
        return harness.view->rootObject()->findChild<QQuickItem *>(QString::fromLatin1(name));
    }

    void shot(Harness &harness, const QString &name)
    {
        const QString directory = qEnvironmentVariable("TAVERN_LOGIN_SCREENSHOTS");
        if (directory.isEmpty() || !harness.view)
            return;
        QTest::qWait(400);
        QDir().mkpath(directory);
        harness.view->grabWindow().save(directory + QLatin1Char('/') + name + QStringLiteral(".png"));
    }

    // Waits until the view shows the page (its first load ended well) and
    // the page has painted.
    bool waitForPage(Harness &harness)
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < webTimeout) {
            QQuickItem *web = item(harness, "loginWebView");
            if (web && web->property("shownOnce").toBool()) {
                QTest::qWait(1200);
                return true;
            }
            QTest::qWait(30);
        }
        return false;
    }

    // Pixels of the grabbed window within `tolerance` of `colour`, in the
    // page's part of the panel (right of the text column).
    static int pixelsNear(const QImage &image, const QColor &colour, int tolerance = 10, int fromX = 0, int toX = -1)
    {
        int count = 0;
        const int end = toX < 0 ? image.width() : toX;
        for (int y = 0; y < image.height(); ++y)
            for (int x = fromX; x < end; ++x) {
                const QColor c = image.pixelColor(x, y);
                if (std::abs(c.red() - colour.red()) <= tolerance && std::abs(c.green() - colour.green()) <= tolerance
                    && std::abs(c.blue() - colour.blue()) <= tolerance)
                    ++count;
            }
        return count;
    }

    // Runs this binary as `tavern login --callback URI`. With `hold`, the
    // helper stops after taking the argument out of argv until it gets a
    // line on stdin, and `cmdline` gets /proc/<pid>/cmdline of that moment.
    struct HelperResult {
        int exitCode = -1;
        QByteArray output;
        QByteArray cmdline;
    };
    HelperResult runHelper(const QByteArray &uri, bool hold)
    {
        HelperResult result;
        QProcess helper;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("TAVERN_LOGIN_HELPER"), QStringLiteral("1"));
        if (hold)
            environment.insert(QStringLiteral("TAVERN_LOGIN_HELPER_HOLD"), QStringLiteral("1"));
        helper.setProcessEnvironment(environment);
        helper.setProcessChannelMode(QProcess::SeparateChannels);
        helper.start(QCoreApplication::applicationFilePath(),
                     {QStringLiteral("login"), QStringLiteral("--callback"), QString::fromLatin1(uri)});
        if (!helper.waitForStarted(5000))
            return result;
        if (hold) {
            QByteArray early;
            for (int waited = 0; !early.contains("argument-taken") && waited < 10000; waited += 20) {
                QTest::qWait(20);
                early += helper.readAllStandardOutput();
            }
            QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(helper.processId()));
            if (cmdline.open(QIODevice::ReadOnly))
                result.cmdline = cmdline.readAll();
            helper.write("\n");
        }
        // The event loop keeps turning so the controller can answer.
        for (int waited = 0; helper.state() != QProcess::NotRunning && waited < 20000; waited += 20)
            QTest::qWait(20);
        result.exitCode = helper.exitCode();
        result.output = helper.readAllStandardOutput() + helper.readAllStandardError();
        return result;
    }

    // `gio open URI` as a browser's launcher runs it: the throwaway data and
    // configuration directories under `xdg`, the private bus, nothing of the
    // session. Its exit status and output.
    QPair<bool, QByteArray> runGio(const QString &xdg, const QString &busAddress, const QByteArray &uri)
    {
        QProcess open;
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
        environment.insert(QStringLiteral("HOME"), m_root + QStringLiteral("/home"));
        environment.insert(QStringLiteral("XDG_DATA_HOME"), xdg + QStringLiteral("/data"));
        environment.insert(QStringLiteral("XDG_DATA_DIRS"), xdg + QStringLiteral("/data"));
        environment.insert(QStringLiteral("XDG_CONFIG_HOME"), xdg + QStringLiteral("/config"));
        environment.insert(QStringLiteral("XDG_CONFIG_DIRS"), xdg + QStringLiteral("/config"));
        environment.insert(QStringLiteral("XDG_CACHE_HOME"), xdg + QStringLiteral("/cache"));
        environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), m_root + QStringLiteral("/run"));
        environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), busAddress);
        environment.insert(QStringLiteral("GIO_USE_VFS"), QStringLiteral("local"));
        environment.insert(QStringLiteral("GIO_USE_VOLUME_MONITOR"), QStringLiteral("unix"));
        open.setProcessEnvironment(environment);
        open.setProcessChannelMode(QProcess::MergedChannels);
        open.start(QStandardPaths::findExecutable(QStringLiteral("gio")), {QStringLiteral("open"), QString::fromLatin1(uri)});
        if (!open.waitForStarted(5000))
            return {false, "gio did not start"};
        for (int waited = 0; open.state() != QProcess::NotRunning && waited < 30000; waited += 20)
            QTest::qWait(20);
        // gio names the address when it fails: never the token in a message.
        QByteArray said = open.readAll();
        for (const QByteArray &spelling : m_site.allTokenSpellings())
            said.replace(spelling, "<token>");
        return {open.exitStatus() == QProcess::NormalExit && open.exitCode() == 0, said};
    }

    static bool writeFile(const QString &path, const QByteArray &bytes)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
    }

    static QByteArray readFileBytes(const QString &path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // The keys of a desktop entry's or service file's group (comments and
    // the group line left out).
    static QMap<QByteArray, QByteArray> keysOf(const QByteArray &file)
    {
        QMap<QByteArray, QByteArray> keys;
        for (const QByteArray &line : file.split('\n')) {
            const qsizetype equals = line.indexOf('=');
            if (line.startsWith('#') || line.startsWith('[') || equals <= 0)
                continue;
            keys.insert(line.left(equals), line.mid(equals + 1));
        }
        return keys;
    }

private slots:
    void initTestCase()
    {
        m_root = testRoot();
        QVERIFY(!m_root.isEmpty());
        QVERIFY(m_site.start());
        QDesktopServices::setUrlHandler(QStringLiteral("http"), &m_browser, "open");
        QDesktopServices::setUrlHandler(QStringLiteral("https"), &m_browser, "open");
        QDesktopServices::setUrlHandler(QStringLiteral("blizzard-hearthstone"), &m_browser, "open");
        QDesktopServices::setUrlHandler(QStringLiteral("wtcg"), &m_browser, "open");

        // A stand-in for xdg-mime that keeps the handler in a file.
        const QString tools = m_root + QStringLiteral("/testtools");
        QDir().mkpath(tools);
        m_mimeFile = tools + QStringLiteral("/handler");
        m_fakeMime = tools + QStringLiteral("/xdg-mime");
        QFile script(m_fakeMime);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("#!/bin/sh\nf=\"" + m_mimeFile.toUtf8()
                     + "\"\ncase \"$1\" in\n  query) cat \"$f\" 2>/dev/null; exit 0 ;;\n"
                       "  default) printf '%s\\n' \"$2\" > \"$f\"; printf '%s\\n' \"$@\" > \"$f.args\" ;;\nesac\n");
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        QQuickStyle::setStyle(QStringLiteral("Material"));
    }

    // --- the address policy (no web view) --------------------------------

    void loginUrlIsTheCardsAddress()
    {
        QCOMPARE(login::battleNetPolicy().loginUrl.toEncoded(),
                 QByteArray("https://battle.net/login/?ref=blizzard-hearthstone://localhost:0/&app=wtcg"));
    }

    void policyClassifies_data()
    {
        QTest::addColumn<QString>("url");
        QTest::addColumn<bool>("mainFrame");
        QTest::addColumn<int>("verdict");
        using V = login::Verdict;
        auto row = [](const char *name, const char *url, bool main, V verdict) {
            QTest::newRow(name) << QString::fromLatin1(url) << main << static_cast<int>(verdict);
        };
        row("battle.net", "https://battle.net/login/", true, V::Allow);
        row("identity", "https://identity.battle.net/login/en-us", true, V::Allow);
        row("eu resume", "https://eu.battle.net/login/resume?x=1", true, V::Allow);
        row("blizzard.com", "https://www.blizzard.com/legal/privacy", true, V::Allow);
        row("http battle.net", "http://eu.battle.net/login/en/", true, V::Blocked);
        row("look-alike", "https://evilbattle.net/login", true, V::Blocked);
        row("suffix trick", "https://eu.battle.net.example.org/login", true, V::Blocked);
        row("google", "https://accounts.google.com/o/oauth2/auth", true, V::Allow);
        row("apple", "https://appleid.apple.com/auth/authorize", true, V::Allow);
        row("steam", "https://steamcommunity.com/openid/login", true, V::Allow);
        row("unknown provider", "https://login.example.org/", true, V::Blocked);
        row("linking", "https://account.battle.net/creation/flow/linking?x=1", true, V::LinkingDeadEnd);
        row("creation", "https://account.battle.net/creation/flow/creation-full", true, V::CreationDeadEnd);
        row("account other", "https://account.battle.net/overview", true, V::Allow);
        row("callback", "blizzard-hearthstone://localhost:0/?ST=EU-X", true, V::Callback);
        row("callback case", "Blizzard-Hearthstone://localhost:0/?ST=EU-X", true, V::Callback);
        row("wtcg", "wtcg://localhost:0/?ST=EU-X", true, V::Callback);
        row("file", "file:///etc/passwd", true, V::Blocked);
        row("javascript", "javascript:alert(1)", true, V::Blocked);
        row("data main", "data:text/html,hi", true, V::Blocked);
        row("about:blank", "about:blank", true, V::Allow);
        row("frame https", "https://hcaptcha.com/checkbox", false, V::Allow);
        row("frame file", "file:///etc/passwd", false, V::Blocked);
        row("frame callback", "blizzard-hearthstone://localhost:0/?ST=EU-X", false, V::Callback);
    }
    void policyClassifies()
    {
        QFETCH(QString, url);
        QFETCH(bool, mainFrame);
        QFETCH(int, verdict);
        QCOMPARE(static_cast<int>(login::classify(login::battleNetPolicy(), QUrl(url), mainFrame)), verdict);
    }

    void logTextHasNoQuery()
    {
        const login::LoginPolicy policy = login::battleNetPolicy();
        // A made-up site and a made-up return: of a callback only the scheme,
        // the host and the port are left, of a known site only its host, its
        // port and the word for its path; never a query field, a path or a
        // fragment.
        login::LoginPolicy madeUp;
        madeUp.siteDomains = {QStringLiteral("gate.tavern.test")};
        QCOMPARE(login::describeForLog(madeUp, QUrl(QStringLiteral("wtcg://LOCALHOST:0/?flowTrackingId=4d2&ST=ZZ-0451-not-a-token"))),
                 QStringLiteral("wtcg://localhost:0"));
        QCOMPARE(login::describeForLog(madeUp,
                                       QUrl(QStringLiteral("https://desk.gate.tavern.test:8443/steps/2?ticket=0451-made-up&lang=xx#later"))),
                 QStringLiteral("https://*.gate.tavern.test:8443 (path)"));
        // Nothing free-form from the address, whatever its part.
        const QStringList secrets = {
            "https://eu.battle.net/login/EU-SECRET-IN-PATH",
            "https://evil-SECRET.example/x",
            "data:text/html,SECRET-IN-DATA",
            "blob:https://eu.battle.net/SECRET-UUID",
            "SECRETSCHEME://host/",
            "blizzard-hearthstone://SECRET-HOST/?ST=x",
            "https://account.battle.net/creation/flow/linking/SECRET",
            "https://accounts.google.com/o/SECRET",
        };
        for (const QString &address : secrets) {
            const QString text = login::describeForLog(policy, QUrl(address));
            QVERIFY2(!text.contains(QStringLiteral("SECRET"), Qt::CaseInsensitive), qPrintable(text));
        }
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://account.battle.net/creation/flow/linking?x=1"))),
                 QStringLiteral("https://account.battle.net (linking path)"));
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("data:text/html,x"))), QStringLiteral("data:"));
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://evil.example/"))), QStringLiteral("https://<other host>/"));
    }

    void logTextNamesNoUnknownSubdomain()
    {
        // A host under an allowed domain may carry any
        // text in its first labels; the log shows a host the policy names
        // exactly, else only the allowed domain under "*.".
        const login::LoginPolicy policy = login::battleNetPolicy();
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://user-SECRET-label.battle.net/x"))),
                 QStringLiteral("https://*.battle.net (path)"));
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://a.b.SECRET.accounts.google.com/"))),
                 QStringLiteral("https://*.google.com/"));
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://SECRET.xboxlive.com/"))), QStringLiteral("https://*.xboxlive.com/"));
        // The hosts the login is known to pass through keep their names.
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://eu.battle.net/login/x"))), QStringLiteral("https://eu.battle.net (path)"));
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://battle.net/"))), QStringLiteral("https://battle.net/"));
        QCOMPARE(login::describeForLog(policy, QUrl(QStringLiteral("https://accounts.google.com/o/x"))),
                 QStringLiteral("https://accounts.google.com (path)"));
        login::LoginPolicy madeUp;
        madeUp.siteDomains = {QStringLiteral("gate.tavern.test")};
        QCOMPARE(login::describeForLog(madeUp, QUrl(QStringLiteral("https://desk-SECRET.gate.tavern.test:8443/"))),
                 QStringLiteral("https://*.gate.tavern.test:8443/"));
        QCOMPARE(login::describeForLog(madeUp, QUrl(QStringLiteral("https://gate.tavern.test/"))), QStringLiteral("https://gate.tavern.test/"));
    }

    // --- the callback shape record ----------------------------------------

    void shapeKeepsNamesOnly()
    {
        const login::CallbackShape shape = login::describeCallback(
            "blizzard-hearthstone://localhost:0/?accountId=987654321&ST=EU-SECRET-VALUE-42&flow_type=hard_account_login&STT=x#frag");
        QCOMPARE(shape.scheme, QStringLiteral("blizzard-hearthstone"));
        QCOMPARE(shape.host, QStringLiteral("localhost"));
        QCOMPARE(shape.port, 0);
        QCOMPARE(shape.path, QStringLiteral("/"));
        QCOMPARE(shape.fieldNames, QStringList({"accountId", "ST", "flow_type", "STT"}));
        QVERIFY(shape.hasFragment);
        const QByteArray json = QJsonDocument(login::callbackShapeRecord(shape, "web-view", "token-saved")).toJson();
        QVERIFY(!json.contains("SECRET"));
        QVERIFY(!json.contains("987654321"));
        QVERIFY(!json.contains("hard_account"));

        // A "name" that is really a value is not copied; nor is a
        // name-like field outside the known list, a path, or a host.
        const login::CallbackShape odd = login::describeCallback(
            "blizzard-hearthstone://localhost:0/EU-SECRET?EU-SECRET%2Bx&a b=1&SECRETNAME&code=1");
        QCOMPARE(odd.fieldNames, QStringList({"<other>", "<other>", "<other>", "<other>"}));
        QCOMPARE(odd.path, QStringLiteral("<other>"));
        QVERIFY(!QJsonDocument(login::callbackShapeRecord(odd, "web-view", "bad-callback")).toJson().contains("SECRET"));
        const login::CallbackShape foreign = login::describeCallback("https://SECRET-HOST.example:443/SECRET?flowTrackingId=1");
        QCOMPARE(foreign.scheme, QStringLiteral("<other>"));
        QCOMPARE(foreign.host, QStringLiteral("<other>"));
        QCOMPARE(foreign.fieldNames, QStringList({"flowTrackingId"}));
        QVERIFY(!QJsonDocument(login::callbackShapeRecord(foreign, "web-view", "bad-callback")).toJson().contains("SECRET"));
    }

    void shapeRecordedUntilASuccess()
    {
        const QString path = m_root + QStringLiteral("/state/tavern/shape-order.json");
        m_shapeRecords.append(path);
        const auto shape = login::describeCallback("blizzard-hearthstone://localhost:0/?accountId=1");
        QVERIFY(login::recordCallbackShape(path, login::callbackShapeRecord(shape, "web-view", "bad-callback")));
        QVERIFY(login::recordCallbackShape(path, login::callbackShapeRecord(shape, "web-view", "token-saved")));
        QVERIFY(!login::recordCallbackShape(path, login::callbackShapeRecord(shape, "web-view", "bad-callback")));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(file.readAll()).object().value("outcome").toString(), QStringLiteral("token-saved"));
        QCOMPARE(QFileInfo(path).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFileDevice::Permissions());
    }

    // --- the command line's argument --------------------------------------

    void argumentIsTakenOutOfArgv()
    {
        char program[] = "tavern";
        char command[] = "login";
        char flag[] = "--callback";
        char value[] = "blizzard-hearthstone://localhost:0/?ST=EU-ARGV-SECRET";
        char *argv[] = {program, command, flag, value, nullptr};
        const auto argument = login::CallbackArgument::extract(4, argv);
        QVERIFY(argument.present());
        QCOMPARE(QByteArray(reinterpret_cast<const char *>(argument.bytes().data()), qsizetype(argument.bytes().size())),
                 QByteArray("blizzard-hearthstone://localhost:0/?ST=EU-ARGV-SECRET"));
        QCOMPARE(QByteArray(value, sizeof value - 1), QByteArray(sizeof value - 1, '\0'));

        char joined[] = "--callback=blizzard-hearthstone://localhost:0/?ST=EU-JOINED";
        char *argv2[] = {program, command, joined, nullptr};
        const auto second = login::CallbackArgument::extract(3, argv2);
        QVERIFY(second.present());
        QCOMPARE(QByteArray(joined), QByteArray("--callback="));
    }

    // --- logins in the web view -------------------------------------------

    void tokenSaved_data()
    {
        QTest::addColumn<QString>("variant");
        QTest::newRow("302 redirect") << "redirect302";
        QTest::newRow("script redirect") << "redirectjs";
        QTest::newRow("link click") << "linkclick";
        QTest::newRow("through an identity provider") << "idp";
        QTest::newRow("escaped plus in ST") << "plus";
    }
    void tokenSaved()
    {
        QFETCH(QString, variant);
        auto harness = makeHarness(variant);
        QSignalSpy finished(harness->controller.get(), &LC::finished);
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, webTimeout);
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(harness->controller->loggedIn());
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor(variant.toUtf8()));
        QCOMPARE(QFileInfo(game::tokenFilePath(harness->gameDirectory)).permissions() & ~(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser),
                 QFileDevice::Permissions());
        // Nothing went to the desktop: no browser, no handler.
        QVERIFY(m_browser.urls.isEmpty());
        QCOMPARE(QGuiApplication::allWindows().size(), 1);

        QFile record(harness->shapeRecord);
        QVERIFY(record.open(QIODevice::ReadOnly));
        const QJsonObject shape = QJsonDocument::fromJson(record.readAll()).object();
        QCOMPARE(shape.value("outcome").toString(), QStringLiteral("token-saved"));
        QCOMPARE(shape.value("source").toString(), QStringLiteral("web-view"));
        QCOMPARE(shape.value("scheme").toString(), QStringLiteral("blizzard-hearthstone"));
        QCOMPARE(shape.value("fields").toArray().toVariantList(), QVariantList({"accountId", "ST", "flow_type"}));
        if (variant == QLatin1String("redirect302"))
            shot(*harness, QStringLiteral("logged-in"));
    }

    void frameCannotEndTheLogin()
    {
        auto harness = makeHarness(QStringLiteral("frame"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->currentHost(), QStringLiteral("battle.localhost"), webTimeout);
        QTest::qWait(1500);
        QCOMPARE(harness->controller->state(), LC::State::Browsing);
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));
    }

    // A new window's request does not say which frame asked for
    // it, so the callback through window.open ends nothing.
    void windowOpenCannotEndTheLogin()
    {
        auto harness = makeHarness(QStringLiteral("windowopen"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->currentHost(), QStringLiteral("battle.localhost"), webTimeout);
        QTest::qWait(1500);
        QCOMPARE(harness->controller->state(), LC::State::Browsing);
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));
        QVERIFY(m_browser.urls.isEmpty());
        QCOMPARE(QGuiApplication::allWindows().size(), 1);
    }

    void badCallbackSavesNothing_data()
    {
        QTest::addColumn<QString>("variant");
        QTest::addColumn<int>("failure");
        QTest::newRow("no ST") << "nost" << int(LC::Failure::BadCallback);
        QTest::newRow("ST twice") << "twost" << int(LC::Failure::BadCallback);
        QTest::newRow("wtcg alias") << "wtcg" << int(LC::Failure::UnexpectedCallback);
    }
    void badCallbackSavesNothing()
    {
        QFETCH(QString, variant);
        QFETCH(int, failure);
        auto harness = makeHarness(variant);
        // An earlier login's file stays as it was.
        const QByteArray previous(32, 'A');
        {
            QFile file(game::tokenFilePath(harness->gameDirectory));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(previous);
        }
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::Failed, webTimeout);
        QCOMPARE(int(harness->controller->failure()), failure);
        QFile file(game::tokenFilePath(harness->gameDirectory));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), previous);
        QVERIFY(m_browser.urls.isEmpty());
        QVERIFY(!harness->controller->message().isEmpty());
        if (variant == QLatin1String("wtcg"))
            shot(*harness, QStringLiteral("failed-unexpected-callback"));
    }

    void blockedHostIsNeverLoaded()
    {
        auto harness = makeHarness(QStringLiteral("blocked"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->notice(), LC::Notice::BlockedPage, webTimeout);
        QCOMPARE(harness->controller->noticeHost(), QStringLiteral("evil.localhost"));
        // The address chip still names the page that is shown.
        QCOMPARE(harness->controller->currentHost(), QStringLiteral("battle.localhost"));
        QVERIFY(!harness->controller->noticeCanOpen()); // not https
        QCOMPARE(harness->controller->state(), LC::State::Browsing);
        QTest::qWait(500);
        QVERIFY(!m_site.sawHost("evil"));
        shot(*harness, QStringLiteral("browsing-blocked-notice"));
        harness->controller->dismissNotice();
        QCOMPARE(harness->controller->notice(), LC::Notice::None);
    }

    void newWindowIsOfferedToTheBrowser()
    {
        auto harness = makeHarness(QStringLiteral("popup"));
        const int windows = int(QGuiApplication::allWindows().size());
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->notice(), LC::Notice::ExternalWindow, webTimeout);
        QCOMPARE(harness->controller->noticeHost(), QStringLiteral("example.invalid"));
        QVERIFY(harness->controller->noticeCanOpen());
        QCOMPARE(int(QGuiApplication::allWindows().size()), windows);
        harness->controller->openNoticeInBrowser();
        QCOMPARE(m_browser.urls.value(0), QUrl(QStringLiteral("https://example.invalid/privacy")));
        m_browser.urls.clear();
        QCOMPARE(harness->controller->state(), LC::State::Browsing);
    }

    void linkingIsADeadEnd()
    {
        auto harness = makeHarness(QStringLiteral("linking"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::Failed, webTimeout);
        QCOMPARE(harness->controller->failure(), LC::Failure::AccountLinkingRequired);
        QVERIFY(harness->controller->message().contains(QStringLiteral("account.battle.net")));
        QVERIFY(harness->controller->message().contains(QStringLiteral("e-mail and password")));
        QVERIFY(!m_site.sawHost("account.battle"));
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));
        shot(*harness, QStringLiteral("failed-linking"));

        // Every button of the panel is reachable with Tab. The panel is laid
        // out after the state changes, so its buttons are waited for.
        QSet<QString> expected;
        const auto visibleButtons = [&] {
            QSet<QString> names;
            for (QQuickItem *button : harness->view->rootObject()->findChildren<QQuickItem *>())
                if (button->property("isLoginButton").toBool() && button->isVisible())
                    names.insert(button->objectName());
            return names;
        };
        QTRY_VERIFY((expected = visibleButtons()).contains(QStringLiteral("accountSiteButton")));
        QSet<QString> focused;
        for (int i = 0; i < 12; ++i) {
            QTest::keyClick(harness->view.get(), Qt::Key_Tab);
            if (QQuickItem *active = harness->view->activeFocusItem())
                focused.insert(active->objectName());
        }
        QVERIFY2(focused.contains(expected), qPrintable(QStringList(focused.values()).join(',')));

        // Enter on the focused "Open account.battle.net" opens it outside.
        item(*harness, "accountSiteButton")->forceActiveFocus();
        QTest::keyClick(harness->view.get(), Qt::Key_Return);
        QCOMPARE(m_browser.urls.value(0), QUrl(QStringLiteral("https://account.battle.net/")));
        m_browser.urls.clear();
    }

    void creationIsADeadEnd()
    {
        auto harness = makeHarness(QStringLiteral("creation"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::Failed, webTimeout);
        QCOMPARE(harness->controller->failure(), LC::Failure::AccountCreationStarted);
        QVERIFY(!m_site.sawHost("account.battle"));
    }

    void unreachableSiteFails()
    {
        auto harness = makeHarness(QStringLiteral("form"));
        auto options = optionsFor(QStringLiteral("form"));
        // A port nothing listens on (and not one of Chromium's unsafe ports).
        quint16 closedPort = 0;
        {
            QTcpServer probe;
            QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
            closedPort = probe.serverPort();
        }
        options.policy.loginUrl = QUrl(QStringLiteral("http://battle.localhost:%1/login").arg(closedPort));
        harness->view.reset();
        harness->controller = std::make_unique<LC>(options);
        harness->controller->setProfile(profileFor(harness->gameDirectory));
        harness->view = std::make_unique<QQuickView>();
        harness->view->setInitialProperties({{"controller", QVariant::fromValue(harness->controller.get())}});
        harness->view->setSource(QUrl(QString::fromLatin1(login::loginViewUrl)));
        harness->view->resize(960, 640);
        harness->view->show();
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::Failed, webTimeout);
        QCOMPARE(harness->controller->failure(), LC::Failure::NetworkError);
        QVERIFY(harness->controller->detail().contains(QStringLiteral("battle.localhost")));
        QVERIFY2(harness->controller->detail().contains(QStringLiteral("CONNECTION_REFUSED")),
                 qPrintable(harness->controller->detail()));
        shot(*harness, QStringLiteral("failed-network"));
    }

    void downloadIsRefused()
    {
        auto harness = makeHarness(QStringLiteral("download"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->notice(), LC::Notice::Download, webTimeout);
        QCOMPARE(harness->controller->state(), LC::State::Browsing);
    }

    void formRendersOnADarkGround()
    {
        auto harness = makeHarness(QStringLiteral("form"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->currentHost(), QStringLiteral("battle.localhost"), webTimeout);
        QTest::qWait(1200);
        const QImage image = harness->view->grabWindow();
        // The page's transparent ground shows the view's dark one.
        const QColor corner = image.pixelColor(image.width() / 2, image.height() - 30);
        QVERIFY2(corner.lightness() < 40, qPrintable(corner.name()));
        QVERIFY(item(*harness, "addressChip")->isVisible());
        shot(*harness, QStringLiteral("browsing-fake-form"));

        // Escape stops the login.
        QTest::keyClick(harness->view.get(), Qt::Key_Escape);
        QTRY_COMPARE(harness->controller->state(), LC::State::Cancelled);
        shot(*harness, QStringLiteral("cancelled"));
    }

    // Cancelling keeps account A; a new login starts without A's cookies
    // and replaces A's file with B's.
    void switchAccountStartsFresh()
    {
        auto harness = makeHarness(QStringLiteral("sequence"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, webTimeout);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("redirect302"));
        harness->controller->acknowledge();
        shot(*harness, QStringLiteral("idle-logged-in"));

        harness->controller->switchAccount();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->currentHost(), QStringLiteral("battle.localhost"), webTimeout);
        harness->controller->cancel();
        QCOMPARE(harness->controller->state(), LC::State::Cancelled);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("redirect302"));

        harness->controller->switchAccount();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, webTimeout);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("accountb"));

        QList<QByteArray> cookies;
        for (const auto &hit : m_site.hits())
            if (hit.path == "/sequence")
                cookies.append(hit.cookie);
        QCOMPARE(cookies.size(), 3);
        QCOMPARE(cookies, QList<QByteArray>({{}, {}, {}}));
    }

    void logOutRemovesTheToken()
    {
        auto harness = makeHarness(QStringLiteral("redirect302"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, webTimeout);
        harness->controller->acknowledge();
        QTRY_VERIFY(item(*harness, "logOutButton")->isVisible());
        harness->controller->logOut();
        QCOMPARE(harness->controller->state(), LC::State::Idle);
        QVERIFY(!harness->controller->loggedIn());
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));
        // Twice is not an error.
        harness->controller->logOut();
        QCOMPARE(harness->controller->state(), LC::State::Idle);
        QTRY_VERIFY(item(*harness, "logInButton")->isVisible());
        shot(*harness, QStringLiteral("idle-logged-out"));
    }

    void noProfileFails()
    {
        LC controller(optionsFor(QStringLiteral("form")));
        QSignalSpy finished(&controller, &LC::finished);
        controller.start();
        QCOMPARE(controller.state(), LC::State::Failed);
        // finished() never comes from inside the call.
        QCOMPARE(finished.size(), 0);
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(controller.failure(), LC::Failure::NoProfile);
        controller.openInSystemBrowser();
        QCOMPARE(controller.failure(), LC::Failure::NoProfile);
        QVERIFY(m_browser.urls.isEmpty());
    }

    // --- the system browser fallback --------------------------------------

    void systemBrowserLoginComesBack()
    {
        auto harness = makeHarness(QStringLiteral("form"));
        QFile::remove(m_mimeFile);
        harness->controller->openInSystemBrowser();
        QCOMPARE(harness->controller->state(), LC::State::WaitingForBrowser);
        QCOMPARE(m_browser.urls.value(0), harness->controller->loginUrl());
        m_browser.urls.clear();
        QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Missing);
        shot(*harness, QStringLiteral("waiting-for-browser"));

        const QByteArray uri = m_site.callbackFor("browser");
        const HelperResult result = runHelper(uri, true);
        QVERIFY2(result.exitCode == 0, result.output.constData());
        QVERIFY(result.output.contains("Logged in."));
        // While the command ran, its command line no longer showed the token.
        QVERIFY(result.cmdline.contains("--callback"));
        QVERIFY(!result.cmdline.contains(m_site.tokenFor("browser")));
        QVERIFY(!result.cmdline.contains("blizzard-hearthstone"));
        QCOMPARE(harness->controller->state(), LC::State::LoggedIn);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("browser"));

        QFile record(harness->shapeRecord);
        QVERIFY(record.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(record.readAll()).object().value("source").toString(),
                 QStringLiteral("system-browser"));

        // The window no longer waits: a second callback is refused.
        const HelperResult late = runHelper(m_site.callbackFor("accountb"), false);
        QCOMPARE(late.exitCode, 1);
        QVERIFY(late.output.contains("not-waiting"));
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("browser"));
    }

    // The command checks who would receive the address before it
    // sends any of it: a directory others may use, one of another user, and
    // a listener of another user are refused, and nothing reaches them.
    void callbackGoesOnlyToThisUsersPrivateSocket()
    {
        const QByteArray callback = "blizzard-hearthstone://localhost:0/?ST=EU-PEER-SECRET";
        const auto bytes = std::span(reinterpret_cast<const unsigned char *>(callback.constData()), std::size_t(callback.size()));
        // A runtime directory others may enter, with someone listening in it.
        const QString shared = m_root + QStringLiteral("/shared-run");
        QDir().mkpath(shared);
        QVERIFY(QFile::setPermissions(shared, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup
                                                  | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther));
        const QString path = shared + QStringLiteral("/tavern-login-callback");
        QLocalServer::removeServer(path);
        QLocalServer stranger;
        QVERIFY(stranger.listen(path));
        const login::Delivery delivery = login::deliverCallback(bytes, path, 2000);
        QCOMPARE(delivery.status, login::Delivery::Status::Refused);
        QVERIFY2(delivery.detail.contains(QStringLiteral("other users")), qPrintable(delivery.detail));
        QVERIFY(!delivery.detail.contains(QStringLiteral("SECRET")));
        QTest::qWait(100);
        QVERIFY(!stranger.hasPendingConnections());
        // The window does not listen there either.
        login::CallbackListener listener([](QByteArray &) { return QJsonObject(); });
        QString error;
        stranger.close();
        QVERIFY(!listener.listen(path, &error));
        QVERIFY2(error.contains(QStringLiteral("other users")), qPrintable(error));
        // The command says so, with the reason in its JSON.
        QByteArray value = callback;
        char program[] = "tavern";
        char flag[] = "--callback";
        char *argv[] = {program, flag, value.data(), nullptr};
        const login::CallbackArgument argument = login::CallbackArgument::extract(3, argv);
        const login::CallbackCommandResult result = login::runCallbackCommand(argument, path);
        QCOMPARE(result.exitCode, 1);
        QCOMPARE(result.json.value("reason").toString(), QStringLiteral("channel-not-private"));
        QVERIFY(!QJsonDocument(result.json).toJson().contains("SECRET"));
        // The peer: this user passes, anyone else does not.
        int pair[2];
        QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
        QVERIFY(login::checkCallbackPeer(pair[0], ::getuid()).isEmpty());
        QVERIFY2(!login::checkCallbackPeer(pair[0], ::getuid() + 1).isEmpty(), "another uid passed");
        ::close(pair[0]);
        ::close(pair[1]);
        int pipe[2];
        QCOMPARE(::pipe(pipe), 0);
        QVERIFY(!login::checkCallbackPeer(pipe[0], ::getuid()).isEmpty());
        ::close(pipe[0]);
        ::close(pipe[1]);
        // A directory of another user: /tmp, which belongs to root on an
        // ordinary system. In a container or a user namespace it may be
        // this user's own, and there is then no such directory to try.
        struct stat tmp{};
        if (::stat("/tmp", &tmp) != 0 || tmp.st_uid == ::getuid())
            QSKIP("/tmp belongs to this user here, so there is no directory of another user to try");
        const login::Delivery root = login::deliverCallback(bytes, QStringLiteral("/tmp/tavern-login-callback-test"), 2000);
        QCOMPARE(root.status, login::Delivery::Status::Refused);
        QVERIFY2(root.detail.contains(QStringLiteral("another user")), qPrintable(root.detail));
    }

    void twoWindowsNeverShareTheCallbackSocket()
    {
        // Two windows of this user start a login at the
        // same moment. The second one's listen runs exactly after the
        // first one has looked for a listener and before it binds. Only one
        // of them may end up listening, and that one gets the callback.
        const QString run = m_root + QStringLiteral("/run-two-windows");
        QVERIFY(QDir().mkpath(run));
        QVERIFY(QFile::setPermissions(run, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QString path = run + QStringLiteral("/tavern-login-callback");
        login::CallbackListener first([](QByteArray &) { return QJsonObject{{"state", "first"}}; });
        login::CallbackListener second([](QByteArray &) { return QJsonObject{{"state", "second"}}; });
        QString firstError, secondError;
        bool secondRan = false;
        bool secondListens = false;
        login::testing::listenerCheckpoint = [&](QStringView point) {
            if (point != u"probed" || secondRan)
                return;
            secondRan = true;
            secondListens = second.listen(path, &secondError);
        };
        const bool firstListens = first.listen(path, &firstError);
        login::testing::listenerCheckpoint = nullptr;
        QVERIFY(secondRan);
        QVERIFY2(!(firstListens && secondListens), "both windows listen on the one name");
        QVERIFY2(firstListens || secondListens, qPrintable(firstError + u'|' + secondError));
        login::CallbackListener &owner = firstListens ? first : second;
        QVERIFY(owner.isListening());
        const QByteArray callback = "blizzard-hearthstone://localhost:0/?ST=EU-FICTIONAL-TWO";
        const auto bytes = std::span(reinterpret_cast<const unsigned char *>(callback.constData()), std::size_t(callback.size()));
        login::Delivery delivery;
        bool delivered = false;
        std::thread client([&] {
            delivery = login::deliverCallback(bytes, path, 3000);
            delivered = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(delivered, 5000);
        client.join();
        QCOMPARE(delivery.status, login::Delivery::Status::Answered);
        QCOMPARE(delivery.state, firstListens ? QStringLiteral("first") : QStringLiteral("second"));
        // A window removes only the socket it bound: one that took the name
        // since (an earlier Tavern that replaced it) stays.
        QVERIFY(QFile::remove(path));
        QLocalServer other;
        QVERIFY(other.listen(path));
        owner.close();
        QVERIFY2(QFileInfo::exists(path), "closing one window removed another's socket");
        QLocalSocket probe;
        probe.connectToServer(path);
        QVERIFY(probe.waitForConnected(1000));
        probe.abort();
        other.close();
        // Nothing of the listeners is left (the name's lock goes with them).
        first.close();
        second.close();
        QCOMPARE(QDir(run).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), QStringList());
    }

    void aLockFileOfMineAtTheCallbackNameIsLeftAlone()
    {
        // A file of mine at the callback lock's name, with
        // contents that are no lock record, is neither truncated nor
        // removed: listen refuses. And close removes only the lock file it
        // holds: an entry that took the name since stays.
        const QString run = m_root + QStringLiteral("/run-lock-file");
        QVERIFY(QDir().mkpath(run));
        QVERIFY(QFile::setPermissions(run, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QString path = run + QStringLiteral("/tavern-login-callback");
        const QString lockPath = path + QStringLiteral(".lock");
        const QByteArray mine = "notes of mine\n";
        const auto write = [](const QString &where, const QByteArray &bytes) {
            QFile file(where);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        const auto read = [](const QString &where) {
            QFile file(where);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("<none>");
        };
        for (const QByteArray &foreign : {mine, QByteArray("  \n")}) {
            QVERIFY(write(lockPath, foreign));
            login::CallbackListener listener([](QByteArray &) { return QJsonObject(); });
            QString error;
            QVERIFY2(!listener.listen(path, &error), "listened with a file of mine as its lock");
            listener.close();
            QCOMPARE(read(lockPath), foreign);
        }
        // An empty one (an earlier window's) is taken over.
        QVERIFY(write(lockPath, QByteArray()));
        {
            login::CallbackListener listener([](QByteArray &) { return QJsonObject(); });
            QString error;
            QVERIFY2(listener.listen(path, &error), qPrintable(error));
            QVERIFY(!read(lockPath).isEmpty());
            // Replaced under it by a file of mine: close leaves that.
            QVERIFY(write(run + QStringLiteral("/other"), mine));
            QVERIFY(::rename(QFile::encodeName(run + QStringLiteral("/other")).constData(), QFile::encodeName(lockPath).constData()) == 0);
            listener.close();
        }
        QCOMPARE(read(lockPath), mine);
        QVERIFY(QFile::remove(lockPath));
    }

    void callbackWithoutAWaitingWindowIsRefused()
    {
        auto harness = makeHarness(QStringLiteral("form"), false);
        const HelperResult result = runHelper(m_site.callbackFor("accountb"), false);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.output.contains("\"reason\":\"not-waiting\""));
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));

        // Nor while the login runs in the window itself.
        auto browsing = makeHarness(QStringLiteral("form"));
        browsing->controller->start();
        const HelperResult second = runHelper(m_site.callbackFor("accountb"), false);
        QCOMPARE(second.exitCode, 1);
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(browsing->gameDirectory)));
    }

    void badCallbackThroughTheBrowserIsReported()
    {
        auto harness = makeHarness(QStringLiteral("form"), false);
        harness->controller->openInSystemBrowser();
        m_browser.urls.clear();
        const HelperResult result = runHelper(m_site.callbackFor("nost"), false);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.output.contains("bad-callback"));
        QCOMPARE(harness->controller->state(), LC::State::Failed);
        QCOMPARE(harness->controller->failure(), LC::Failure::BadCallback);
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));
    }

    void secondWindowCannotWait()
    {
        auto first = makeHarness(QStringLiteral("form"), false);
        auto second = makeHarness(QStringLiteral("form"), false);
        first->controller->openInSystemBrowser();
        second->controller->openInSystemBrowser();
        QCOMPARE(second->controller->failure(), LC::Failure::CallbackChannelUnavailable);
        QCOMPARE(first->controller->state(), LC::State::WaitingForBrowser);
        m_browser.urls.clear();
        const HelperResult result = runHelper(m_site.callbackFor("accountb"), false);
        QCOMPARE(result.exitCode, 0);
        QCOMPARE(decryptTokenFile(first->gameDirectory), m_site.tokenFor("accountb"));
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(second->gameDirectory)));
    }

    void handlerCanBeMadeTavern()
    {
        auto harness = makeHarness(QStringLiteral("form"));
        {
            QFile file(m_mimeFile);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("io.github.someone_else.auth-callback.desktop\n");
        }
        harness->controller->openInSystemBrowser();
        m_browser.urls.clear();
        QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Other);
        QCOMPARE(harness->controller->systemHandler(), QStringLiteral("io.github.someone_else.auth-callback.desktop"));
        QTRY_VERIFY(item(*harness, "handlerWarning")->isVisible());
        shot(*harness, QStringLiteral("waiting-other-handler"));
        harness->controller->makeTavernSystemHandler();
        QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Tavern);
        QFile arguments(m_mimeFile + QStringLiteral(".args"));
        QVERIFY(arguments.open(QIODevice::ReadOnly));
        QCOMPARE(arguments.readAll(), QByteArray("default\nlocal.tavern.Login.desktop\nx-scheme-handler/blizzard-hearthstone\n"
                                                 "x-scheme-handler/wtcg\n"));
        harness->controller->cancel();
    }

    // The entry's name before D-Bus activation, still in a
    // person's settings after an upgrade, is told apart from a stranger's
    // and offered the same button.
    void anEarlierEntryIsOutdated()
    {
        auto harness = makeHarness(QStringLiteral("form"));
        {
            QFile file(m_mimeFile);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("tavern-login.desktop\n");
        }
        harness->controller->openInSystemBrowser();
        m_browser.urls.clear();
        QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Outdated);
        QTRY_VERIFY(item(*harness, "handlerWarning")->isVisible());
        QVERIFY(item(*harness, "makeHandlerButton")->isVisible());
        shot(*harness, QStringLiteral("waiting-outdated-handler"));
        harness->controller->makeTavernSystemHandler();
        QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Tavern);
        harness->controller->cancel();
    }

    // --- the saved login's status ---------------------------------

    void loginStatusNeverShowsTheToken()
    {
        auto harness = makeHarness(QStringLiteral("form"), false);
        const QString game = harness->gameDirectory;
        const QString store = game::tokenStorePath(game);
        const auto status = [&](QStringView user = u"fixture-11") { return login::loginStatus(game, user); };
        login::LoginStatusResult result = status();
        QCOMPARE(result.exitCode, login::loginNoneExit);
        QCOMPARE(result.json.value("state").toString(), QStringLiteral("none"));
        QVERIFY(!harness->controller->loggedIn());

        // A login saved as the window saves one.
        auto token = game::tokenFromCallback(m_site.callbackFor("accountb"));
        QVERIFY(token.ok());
        QVERIFY(game::writeTokenFile(profileFor(game), token.value()).ok());
        result = status();
        QCOMPARE(result.exitCode, login::loginSavedExit);
        QCOMPARE(result.json.value("state").toString(), QStringLiteral("saved"));
        QCOMPARE(result.json.value("path").toString(), store);
        QVERIFY(harness->controller->loggedIn());
        QCOMPARE(harness->controller->message(), QStringLiteral("You are logged in to Battle.net."));
        const QByteArray saved = [&] {
            QFile file(store);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        }();
        // Another user name: the same file does not decrypt.
        result = status(u"someone-else");
        QCOMPARE(result.exitCode, login::loginDamagedExit);
        QCOMPARE(result.json.value("reason").toString(), QStringLiteral("unreadable"));

        // A file of a token's size that does not decrypt is no
        // login, for the command and the window alike.
        const auto overwrite = [&](const QByteArray &bytes) {
            QFile file(store);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        QVERIFY(overwrite(QByteArray(48, 'x')));
        QVERIFY(game::tokenFilePresent(game));
        result = status();
        QCOMPARE(result.exitCode, login::loginDamagedExit);
        QCOMPARE(result.json.value("state").toString(), QStringLiteral("damaged"));
        QVERIFY(!harness->controller->loggedIn());
        QCOMPARE(harness->controller->message(), QStringLiteral("Log in with your Battle.net account to play."));
        // Truncated.
        QVERIFY(overwrite(saved.first(saved.size() - 5)));
        result = status();
        QCOMPARE(result.exitCode, login::loginDamagedExit);
        QCOMPARE(result.json.value("reason").toString(), QStringLiteral("cut-short"));
        QVERIFY(!harness->controller->loggedIn());
        // A foreign link at <game>/token, with Tavern's own file good again.
        QVERIFY(overwrite(saved));
        QVERIFY(QFile::remove(game::tokenFilePath(game)));
        QVERIFY(QFile::link(store, game::tokenFilePath(game)));
        result = status();
        QCOMPARE(result.exitCode, login::loginDamagedExit);
        QCOMPARE(result.json.value("reason").toString(), QStringLiteral("foreign-link"));
        QCOMPARE(result.json.value("path").toString(), game::tokenFilePath(game));
        QVERIFY(!harness->controller->loggedIn());
        QVERIFY(QFile::remove(game::tokenFilePath(game)));
        QVERIFY(game::placeTokenLink(game, game).ok());
        QCOMPARE(status().exitCode, login::loginSavedExit);

        // Never any part of the token, in the sentence or the JSON.
        for (const QStringView user : {u"fixture-11", u"someone-else"}) {
            const login::LoginStatusResult any = status(user);
            const QByteArray text = any.sentence.toUtf8() + QJsonDocument(any.json).toJson();
            for (const QByteArray &spelling : m_site.allTokenSpellings())
                QVERIFY2(!text.contains(spelling), text.constData());
            QVERIFY(!text.contains(saved.toHex()));
        }
        QVERIFY(game::removeTokenFile(game, u"fixture-11").ok());
    }

    // --- the browser's way back over D-Bus ----------------------

    void dbusActivationCarriesTheLogin()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("dbus-daemon")).isEmpty())
            QSKIP("dbus-daemon is not installed");
        PrivateBus bus;
        QString error;
        const QString program = QCoreApplication::applicationFilePath();
        QVERIFY2(bus.start(m_root + QStringLiteral("/testtools/dbus"), program + QStringLiteral(" login --dbus-activated"), &error),
                 qPrintable(error));
        const QString name = QString::fromLatin1(login::loginServiceName);
        QVERIFY(!bus.connection.interface()->isServiceRegistered(name).value());
        QVERIFY(bus.connection.interface()->activatableServiceNames().value().contains(name));

        auto harness = makeHarness(QStringLiteral("form"), false);
        harness->controller->openInSystemBrowser();
        QCOMPARE(harness->controller->state(), LC::State::WaitingForBrowser);
        m_browser.urls.clear();

        // Open activates the service by its name; the address travels in the
        // call and reaches the waiting window.
        const QDBusPendingCall first = bus.open({QString::fromLatin1(m_site.callbackFor("dbus"))});
        QVERIFY(first.isFinished());
        QVERIFY2(!first.isError(), qPrintable(first.error().name() + QStringLiteral(": ") + first.error().message()));
        QCOMPARE(harness->controller->state(), LC::State::LoggedIn);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("dbus"));
        QFile record(harness->shapeRecord);
        QVERIFY(record.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(record.readAll()).object().value("source").toString(), QStringLiteral("system-browser"));

        // The bus started the service: its arguments are the service file's,
        // without the address.
        QVERIFY(bus.connection.interface()->isServiceRegistered(name).value());
        const uint pid = bus.connection.interface()->servicePid(name).value();
        QVERIFY(pid != 0 && pid != uint(::getpid()));
        QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(pid));
        QVERIFY(cmdline.open(QIODevice::ReadOnly));
        QCOMPARE(cmdline.readAll(), QFile::encodeName(program) + QByteArray("\0login\0--dbus-activated\0", 24));

        // No login in progress: a second address is dropped and the saved
        // login stays.
        const QDBusPendingCall late = bus.open({QString::fromLatin1(m_site.callbackFor("accountb"))});
        QVERIFY(late.isError());
        QCOMPARE(late.error().name(), QString::fromLatin1(login::errorNotWaiting));
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("dbus"));

        // While a login waits: anything but one login address is dropped
        // before it reaches the window, which goes on waiting.
        harness->controller->acknowledge();
        harness->controller->openInSystemBrowser();
        QCOMPARE(harness->controller->state(), LC::State::WaitingForBrowser);
        m_browser.urls.clear();
        for (const QStringList &uris : {QStringList{QString::fromLatin1(m_site.callbackFor("https"))},
                                        QStringList{QString::fromLatin1(m_site.callbackFor("accountb")), QString::fromLatin1(m_site.callbackFor("browser"))},
                                        QStringList{}}) {
            const QDBusPendingCall refused = bus.open(uris);
            QVERIFY(refused.isError());
            QCOMPARE(refused.error().name(), QString::fromLatin1(login::errorNotALogin));
            QCOMPARE(harness->controller->state(), LC::State::WaitingForBrowser);
        }
        // The game's alias scheme reaches the window, whose own check refuses
        // its token, as for `tavern login --callback`.
        const QDBusPendingCall alias = bus.open({QString::fromLatin1(m_site.callbackFor("wtcg"))});
        QVERIFY(alias.isError());
        QCOMPARE(alias.error().name(), QString::fromLatin1(login::errorFailed));
        QCOMPARE(harness->controller->failure(), LC::Failure::UnexpectedCallback);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("dbus"));
        for (const QDBusPendingCall &call : {late, alias}) {
            const QByteArray text = (call.error().name() + call.error().message()).toUtf8();
            for (const QByteArray &spelling : m_site.allTokenSpellings())
                QVERIFY2(!text.contains(spelling), text.constData());
        }
        // The service goes away by itself once idle.
        QTRY_VERIFY_WITH_TIMEOUT(!bus.connection.interface()->isServiceRegistered(name).value(), 20000);
    }

    // What a launcher that honours DBusActivatable does with the entry as
    // installed: GIO (gio open; GDesktopAppInfo, which GTK programs use)
    // with a throwaway data and configuration directory and the private
    // bus. The entry's Exec is replaced with /bin/false, so the login can
    // only come back by D-Bus.
    void gioOpensTheEntryByDBus()
    {
        const QString gio = QStandardPaths::findExecutable(QStringLiteral("gio"));
        if (gio.isEmpty() || QStandardPaths::findExecutable(QStringLiteral("dbus-daemon")).isEmpty())
            QSKIP("gio or dbus-daemon is not installed");
        PrivateBus bus;
        QString error;
        const QString program = QCoreApplication::applicationFilePath();
        QVERIFY2(bus.start(m_root + QStringLiteral("/testtools/dbus-gio"), program + QStringLiteral(" login --dbus-activated"), &error),
                 qPrintable(error));
        const QString xdg = m_root + QStringLiteral("/testtools/gio");
        QDir().mkpath(xdg + QStringLiteral("/data/applications"));
        QDir().mkpath(xdg + QStringLiteral("/config"));
        QDir().mkpath(xdg + QStringLiteral("/cache"));
        QFile source(QStringLiteral(TAVERN_SOURCE_ROOT "/src/login/local.tavern.Login.desktop"));
        QVERIFY(source.open(QIODevice::ReadOnly));
        QByteArray entry = source.readAll();
        QVERIFY(entry.contains("\nExec=tavern login --callback %u\n"));
        QVERIFY(entry.contains("\nDBusActivatable=true\n"));
        entry.replace("\nExec=tavern login --callback %u\n", "\nExec=/bin/false %u\n");
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(xdg + QStringLiteral("/data/applications/local.tavern.Login.desktop"), entry));
        QVERIFY(write(xdg + QStringLiteral("/config/mimeapps.list"),
                      "[Default Applications]\nx-scheme-handler/blizzard-hearthstone=local.tavern.Login.desktop\n"));

        auto harness = makeHarness(QStringLiteral("form"), false);
        harness->controller->openInSystemBrowser();
        QCOMPARE(harness->controller->state(), LC::State::WaitingForBrowser);
        m_browser.urls.clear();

        QProcess open;
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
        environment.insert(QStringLiteral("HOME"), m_root + QStringLiteral("/home"));
        environment.insert(QStringLiteral("XDG_DATA_HOME"), xdg + QStringLiteral("/data"));
        environment.insert(QStringLiteral("XDG_DATA_DIRS"), xdg + QStringLiteral("/data"));
        environment.insert(QStringLiteral("XDG_CONFIG_HOME"), xdg + QStringLiteral("/config"));
        environment.insert(QStringLiteral("XDG_CONFIG_DIRS"), xdg + QStringLiteral("/config"));
        environment.insert(QStringLiteral("XDG_CACHE_HOME"), xdg + QStringLiteral("/cache"));
        environment.insert(QStringLiteral("XDG_RUNTIME_DIR"), m_root + QStringLiteral("/run"));
        environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), bus.address);
        environment.insert(QStringLiteral("GIO_USE_VFS"), QStringLiteral("local"));
        environment.insert(QStringLiteral("GIO_USE_VOLUME_MONITOR"), QStringLiteral("unix"));
        open.setProcessEnvironment(environment);
        open.setProcessChannelMode(QProcess::MergedChannels);
        open.start(gio, {QStringLiteral("open"), QString::fromLatin1(m_site.callbackFor("gio"))});
        QVERIFY(open.waitForStarted(5000));
        for (int waited = 0; open.state() != QProcess::NotRunning && waited < 30000; waited += 20)
            QTest::qWait(20);
        const QByteArray said = open.readAll();
        for (const QByteArray &spelling : m_site.allTokenSpellings())
            QVERIFY2(!said.contains(spelling), "gio printed the address");
        QVERIFY2(open.exitStatus() == QProcess::NormalExit && open.exitCode() == 0, said.constData());
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, 20000);
        QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("gio"));
        const QString name = QString::fromLatin1(login::loginServiceName);
        QVERIFY(bus.connection.interface()->isServiceRegistered(name).value());
        const uint pid = bus.connection.interface()->servicePid(name).value();
        QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(pid));
        QVERIFY(cmdline.open(QIODevice::ReadOnly));
        QCOMPARE(cmdline.readAll(), QFile::encodeName(program) + QByteArray("\0login\0--dbus-activated\0", 24));
    }

    // --- a Tavern that runs from an AppImage (appimageentry.h) -------------

    // The two Exec rules: the Desktop Entry Specification's quoting with the
    // file's string escapes on top, and dbus-daemon's (values unescaped,
    // then split like a shell's words).
    void appImageExecArguments()
    {
        QCOMPARE(login::desktopExecArgument(QStringLiteral("/opt/Tavern.AppImage")), QStringLiteral("/opt/Tavern.AppImage"));
        QCOMPARE(login::desktopExecArgument(QStringLiteral("/my apps/Tavern.AppImage")), QStringLiteral("\"/my apps/Tavern.AppImage\""));
        QCOMPARE(login::desktopExecArgument(QStringLiteral("/a\"b$c`d\\e;f'g")), QStringLiteral("\"/a\\\\\"b\\\\$c\\\\`d\\\\\\\\e;f'g\""));
        QCOMPARE(login::serviceExecArgument(QStringLiteral("/opt/Tavern.AppImage")), QStringLiteral("'/opt/Tavern.AppImage'"));
        QCOMPARE(login::serviceExecArgument(QStringLiteral("/a'b\\c d\"e$f")), QStringLiteral("'/a'\\\\''b\\\\c d\"e$f'"));
        for (const QString &bad : {QString(), QStringLiteral("/a\nb"), QStringLiteral("/a\rb"), QStringLiteral("/a\tb"), QStringLiteral("/a%b")}) {
            QVERIFY(login::desktopExecArgument(bad).isEmpty());
            QVERIFY(login::serviceExecArgument(bad).isEmpty());
        }
        QVERIFY(login::appImageDesktopEntry(QStringLiteral("/a\nb"), false).isEmpty());
        QCOMPARE(login::writeAppImageEntries(m_root + QStringLiteral("/testtools/never"), QStringLiteral("/a\nb"), false).ok, false);
        const login::EntryChange percent = login::writeAppImageEntries(m_root + QStringLiteral("/testtools/never"), QStringLiteral("/100% apps/T.AppImage"), false);
        QVERIFY(!percent.ok && percent.foreignPath.isEmpty());
        QVERIFY2(percent.error.contains(QStringLiteral("rename or move the image")), qPrintable(percent.error));
        QVERIFY(!QFileInfo::exists(m_root + QStringLiteral("/testtools/never")));
        // Started without FUSE: the entry starts it the same way.
        QVERIFY(login::appImageDesktopEntry(QStringLiteral("/a b"), true).contains("\nExec=env APPIMAGE_EXTRACT_AND_RUN=1 \"/a b\" login --callback %u\n"));
        QVERIFY(login::appImageServiceFile(QStringLiteral("/a b"), true).contains("\nExec='env' 'APPIMAGE_EXTRACT_AND_RUN=1' '/a b' login --dbus-activated\n"));
    }

    // The entry Tavern writes for an image says what the package's entry
    // says, but for Exec (and the key naming the image).
    void appImageEntryIsThePackagesWithItsPath()
    {
        const QByteArray installed = readFileBytes(QStringLiteral(TAVERN_SOURCE_ROOT "/src/login/local.tavern.Login.desktop"));
        const QByteArray written = login::appImageDesktopEntry(QStringLiteral("/opt/Tavern.AppImage"), false);
        QVERIFY(!installed.isEmpty() && written.startsWith("[Desktop Entry]\n"));
        auto expected = keysOf(installed);
        auto got = keysOf(written);
        QCOMPARE(got.take("Exec"), QByteArray("/opt/Tavern.AppImage login --callback %u"));
        QCOMPARE(got.take(login::appImageKey), QByteArray("/opt/Tavern.AppImage"));
        expected.remove("Exec");
        QCOMPARE(got, expected);
        const auto service = keysOf(login::appImageServiceFile(QStringLiteral("/opt/Tavern.AppImage"), false));
        QCOMPARE(service.value("Name"), QByteArray(login::loginServiceName));
        QCOMPARE(service.value("Exec"), QByteArray("'/opt/Tavern.AppImage' login --dbus-activated"));
        QVERIFY(written.split('\n').contains(QByteArray(login::appImageEntryMarker)));
    }

    // $APPIMAGE and $APPDIR count only when they describe this process.
    void appImageVariablesAreCheckedAgainstTheProgram()
    {
        const QString base = m_root + QStringLiteral("/testtools/appimage-trust");
        const QString mount = base + QStringLiteral("/mount");
        const QString program = mount + QStringLiteral("/usr/bin/tavern");
        const QString image = base + QStringLiteral("/Tavern.AppImage");
        QVERIFY(writeFile(program, "#!/bin/sh\n"));
        QByteArray header("\x7f" "ELF\x02\x01\x01\x00" "AI\x02", 11);
        header += QByteArray(64, '\0');
        QVERIFY(writeFile(image, header));
        QVERIFY(writeFile(base + QStringLiteral("/other.AppImage"), QByteArray("\x7f" "ELF\x02\x01\x01\x00\x00\x00\x00", 11) + QByteArray(64, '\0')));
        QString why;
        QCOMPARE(login::appImageFrom(image, mount, program, &why), QFileInfo(image).canonicalFilePath());
        QVERIFY(why.isEmpty());
        // A terminal or editor shipped as an AppImage passes its own
        // variables on to what it starts.
        QVERIFY(login::appImageFrom(image, mount, QCoreApplication::applicationFilePath(), &why).isEmpty());
        QVERIFY2(why.contains(QStringLiteral("another AppImage")), qPrintable(why));
        QVERIFY(login::appImageFrom(base + QStringLiteral("/other.AppImage"), mount, program, &why).isEmpty());
        QVERIFY2(why.contains(QStringLiteral("not a type 2 AppImage")), qPrintable(why));
        QVERIFY(login::appImageFrom(base + QStringLiteral("/missing.AppImage"), mount, program, &why).isEmpty());
        QVERIFY(login::appImageFrom(QStringLiteral("Tavern.AppImage"), mount, program, &why).isEmpty());
        QVERIFY(login::appImageFrom({}, {}, program, &why).isEmpty());
        // This test does not run from an image.
        QVERIFY(login::runningAppImage().isEmpty());
    }

    // The whole way, as on a desktop: the button of a Tavern that runs from
    // an image at an awkward path writes the two files, a real `gio open`
    // and a real dbus-daemon bring the login back through them (by D-Bus and
    // by the Exec line), the image is moved and the next start repairs the
    // files, an installed Tavern removes files that name a deleted image,
    // and files Tavern did not write are never touched.
    void appImageEntryReachesTheLogin()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("gio")).isEmpty()
            || QStandardPaths::findExecutable(QStringLiteral("dbus-daemon")).isEmpty())
            QSKIP("gio or dbus-daemon is not installed");
        const QString xdg = m_root + QStringLiteral("/testtools/appimage");
        const QString data = xdg + QStringLiteral("/data");
        for (const char *sub : {"/data/applications", "/config", "/cache"})
            QDir().mkpath(xdg + QLatin1String(sub));
        const QString desktopPath = login::appImageDesktopPath(data);
        const QString servicePath = login::appImageServicePath(data);
        PrivateBus bus;
        QString error;
        QVERIFY2(bus.start(m_root + QStringLiteral("/testtools/dbus-ai"), {}, &error, data + QStringLiteral("/dbus-1/services")), qPrintable(error));
        QVERIFY(!bus.connection.interface()->activatableServiceNames().value().contains(QLatin1String(login::loginServiceName)));

        // A stand-in for the image: a script that notes how it was started
        // and runs this test program, as the image runs Tavern. Its folder
        // has every character either Exec rule treats specially.
        const QString starts = m_root + QStringLiteral("/testtools/appimage-starts");
        const auto makeImage = [&](const QString &folder) {
            const QString image = folder + QStringLiteral("/Tavern 0.1.AppImage");
            // What the helper says (never the address) goes to a log the
            // test shows when the login does not arrive. Not to gio's own
            // output: gio has exited by then and its pipe is closed, so the
            // first line the helper writes (Qt's warning about a C locale,
            // as in Debian's build system) ended it with SIGPIPE before it
            // handed the login over (measured; a desktop gives a launched
            // program the session's log instead).
            const QByteArray script = "#!/bin/sh\nprintf '%s|%s|%s\\n' \"$0\" \"$1\" \"$2\" >>'" + QFile::encodeName(starts)
                                      + "'\ncase \"$2\" in --callback) TAVERN_LOGIN_HELPER=1; export TAVERN_LOGIN_HELPER; exec >>'"
                                      + QFile::encodeName(starts) + ".out' 2>&1 ;; esac\nexec '"
                                      + QFile::encodeName(QCoreApplication::applicationFilePath()) + "' \"$@\"\n";
            if (!writeFile(image, script))
                return QString();
            QFile::setPermissions(image, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            return image;
        };
        const auto lastStart = [&] { return readFileBytes(starts).trimmed().split('\n').constLast(); };
        const QString place = m_root + QStringLiteral("/testtools/my apps 'quoted' \"double\" $HOME \\back;semi");
        const QString image = makeImage(place);
        QVERIFY(!image.isEmpty());
        const auto fromImage = [&](const QString &path) {
            return [&, path](LC::Options &options) {
                options.appImage = path;
                options.appImageExtractAndRun = false;
                options.dataHome = data;
                options.dataDirs = {xdg + QStringLiteral("/system")};
                options.busAddress = bus.address;
            };
        };
        const auto setMime = [&](const QByteArray &id) {
            QVERIFY(writeFile(m_mimeFile, id + '\n'));
            QVERIFY(writeFile(xdg + QStringLiteral("/config/mimeapps.list"),
                              "[Default Applications]\nx-scheme-handler/blizzard-hearthstone=" + id + "\n"));
        };

        // 1. Started from the image, before the button: the handler names
        //    Tavern's entry, but there is none anywhere.
        setMime(login::loginDesktopId);
        {
            auto harness = makeHarness(QStringLiteral("form"), true, fromImage(image));
            harness->controller->openInSystemBrowser();
            m_browser.urls.clear();
            QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Missing);
            QTRY_VERIFY(item(*harness, "handlerWarning")->isVisible());
            shot(*harness, QStringLiteral("waiting-appimage-no-entry"));

            // 2. The button: both files, 0644, Tavern's marker, the image's path.
            harness->controller->makeTavernSystemHandler();
            QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Tavern);
            QVERIFY(!item(*harness, "handlerWarning")->isVisible());
            for (const QString &path : {desktopPath, servicePath}) {
                struct stat info{};
                QCOMPARE(::lstat(QFile::encodeName(path).constData(), &info), 0);
                QVERIFY(S_ISREG(info.st_mode));
                QCOMPARE(info.st_mode & 07777, mode_t(0644));
                QVERIFY(readFileBytes(path).split('\n').contains(QByteArray(login::appImageEntryMarker)));
            }
            QCOMPARE(readFileBytes(desktopPath), login::appImageDesktopEntry(image, false));
            QVERIFY(readFileBytes(desktopPath).contains(
                QByteArray("Exec=\"/") + QFile::encodeName(m_root).mid(1)
                + "/testtools/my apps 'quoted' \\\\\"double\\\\\" \\\\$HOME \\\\\\\\back;semi/Tavern 0.1.AppImage\" login --callback %u"));
            QCOMPARE(readFileBytes(m_mimeFile + QStringLiteral(".args")).split('\n').value(1), QByteArray(login::loginDesktopId));
            QVERIFY(bus.connection.interface()->activatableServiceNames().value().contains(QLatin1String(login::loginServiceName)));

            // 3. The browser's way back by D-Bus: the bus starts the image
            //    with the service file's arguments.
            const auto [opened, said] = runGio(xdg, bus.address, m_site.callbackFor("gio"));
            QVERIFY2(opened, said.constData());
            QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, 20000);
            QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("gio"));
            QCOMPARE(lastStart(), QFile::encodeName(image) + "|login|--dbus-activated");

            // 4. A launcher that runs Exec instead (the same entry without
            //    DBusActivatable, under another ID).
            harness->controller->acknowledge();
            harness->controller->openInSystemBrowser();
            m_browser.urls.clear();
            QByteArray execOnly = readFileBytes(desktopPath);
            QVERIFY(execOnly.contains("\nDBusActivatable=true\n"));
            execOnly.replace("\nDBusActivatable=true\n", "\n");
            QVERIFY(writeFile(data + QStringLiteral("/applications/tavern-exec-check.desktop"), execOnly));
            setMime("tavern-exec-check.desktop");
            const auto [ran, ranSaid] = runGio(xdg, bus.address, m_site.callbackFor("browser"));
            QVERIFY2(ran, ranSaid.constData());
            QTRY_VERIFY2_WITH_TIMEOUT(harness->controller->state() == LC::State::LoggedIn,
                                      ("the helper said: " + readFileBytes(starts + QStringLiteral(".out"))).constData(), 20000);
            QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("browser"));
            QCOMPARE(lastStart(), QFile::encodeName(image) + "|login|--callback");
            QVERIFY(QFile::remove(data + QStringLiteral("/applications/tavern-exec-check.desktop")));
            setMime(login::loginDesktopId);
        }

        // 5. The image is moved: the next start from the new place sees the
        //    files name the old one and offers the same button.
        const QString movedPlace = m_root + QStringLiteral("/testtools/moved apps");
        QVERIFY(QDir().rename(place, movedPlace));
        const QString moved = movedPlace + QStringLiteral("/Tavern 0.1.AppImage");
        // The service started for the old place has ended (it does once
        // idle), so the bus starts the new one.
        QTRY_VERIFY_WITH_TIMEOUT(!bus.connection.interface()->isServiceRegistered(QLatin1String(login::loginServiceName)).value(), 20000);
        {
            auto harness = makeHarness(QStringLiteral("form"), true, fromImage(moved));
            harness->controller->openInSystemBrowser();
            m_browser.urls.clear();
            QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Moved);
            QCOMPARE(harness->controller->systemHandlerDetail(), image);
            QTRY_VERIFY(item(*harness, "handlerWarning")->isVisible());
            QVERIFY(item(*harness, "makeHandlerButton")->isVisible());
            QVERIFY(item(*harness, "handlerDetail")->isVisible());
            shot(*harness, QStringLiteral("waiting-appimage-moved"));
            harness->controller->makeTavernSystemHandler();
            QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Tavern);
            QCOMPARE(readFileBytes(desktopPath), login::appImageDesktopEntry(moved, false));
            QCOMPARE(readFileBytes(servicePath), login::appImageServiceFile(moved, false));
            const auto [opened, said] = runGio(xdg, bus.address, m_site.callbackFor("accountb"));
            QVERIFY2(opened, said.constData());
            QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::LoggedIn, 20000);
            QCOMPARE(decryptTokenFile(harness->gameDirectory), m_site.tokenFor("accountb"));
            QCOMPARE(lastStart(), QFile::encodeName(moved) + "|login|--dbus-activated");
        }

        // 6. The image is deleted, and an installed Tavern (no image) runs:
        //    the files point nowhere, so it offers the button, which removes
        //    them and lets the package's own entry serve.
        QVERIFY(QFile::remove(moved));
        {
            auto harness = makeHarness(QStringLiteral("form"), true, fromImage(QString()));
            harness->controller->openInSystemBrowser();
            m_browser.urls.clear();
            QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Moved);
            QCOMPARE(harness->controller->systemHandlerDetail(), moved);
            harness->controller->makeTavernSystemHandler();
            QTRY_COMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Tavern);
            QVERIFY(!QFileInfo::exists(desktopPath));
            QVERIFY(!QFileInfo::exists(servicePath));
            harness->controller->cancel();
        }

        // 7. Files Tavern did not write, at either name: the button stops,
        //    says which file, changes nothing; removing leaves them too.
        const QString again = makeImage(movedPlace);
        QVERIFY(!again.isEmpty());
        for (const QString &foreignPath : {desktopPath, servicePath}) {
            const QByteArray theirs = foreignPath == desktopPath ? QByteArray("[Desktop Entry]\nType=Application\nName=Someone's login\nExec=/usr/bin/someone %u\n")
                                                                   : QByteArray("[D-BUS Service]\nName=local.tavern.Login\nExec=/usr/bin/someone\n");
            QVERIFY(writeFile(foreignPath, theirs));
            auto harness = makeHarness(QStringLiteral("form"), true, fromImage(again));
            harness->controller->openInSystemBrowser();
            m_browser.urls.clear();
            QTRY_VERIFY(harness->controller->systemHandlerStatus() != LC::HandlerStatus::Unknown);
            harness->controller->makeTavernSystemHandler();
            QCOMPARE(harness->controller->systemHandlerStatus(), LC::HandlerStatus::Blocked);
            QCOMPARE(harness->controller->systemHandlerDetail(), foreignPath);
            QTRY_VERIFY(item(*harness, "handlerWarning")->isVisible());
            if (foreignPath == desktopPath)
                shot(*harness, QStringLiteral("waiting-appimage-foreign-file"));
            QCOMPARE(readFileBytes(foreignPath), theirs);
            QVERIFY(!QFileInfo::exists(foreignPath == desktopPath ? servicePath : desktopPath));
            const login::EntryChange removed = login::removeAppImageEntries(data);
            QVERIFY(removed.ok);
            QCOMPARE(removed.foreignPath, foreignPath);
            QVERIFY(removed.changed.isEmpty());
            QCOMPARE(readFileBytes(foreignPath), theirs);
            harness->controller->cancel();
            QVERIFY(QFile::remove(foreignPath));
        }
    }

    // --- strings ----------------------------------------------------------

    void everyStringHasPolish()
    {
        QFile catalog(QStringLiteral(TAVERN_SOURCE_ROOT "/src/login/i18n/pl.json"));
        QVERIFY(catalog.open(QIODevice::ReadOnly));
        const QJsonObject polish = QJsonDocument::fromJson(catalog.readAll()).object();
        QStringList sources = LC::allMessages();
        static const QRegularExpression qsTr(QStringLiteral("qsTr\\(\"((?:[^\"\\\\]|\\\\.)*)\""));
        for (const char *name : {"LoginView.qml", "LoginButton.qml", "LoginIcon.qml"}) {
            QFile qml(QStringLiteral(TAVERN_SOURCE_ROOT "/src/login/qml/") + QString::fromLatin1(name));
            QVERIFY(qml.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(qml.readAll());
            for (auto it = qsTr.globalMatch(text); it.hasNext();)
                sources.append(it.next().captured(1));
        }
        sources.removeDuplicates();
        QVERIFY(sources.size() > 40);
        QStringList missing;
        for (const QString &source : sources)
            if (polish.value(source).toString().isEmpty())
                missing.append(source);
        QVERIFY2(missing.isEmpty(), qPrintable(missing.join(QStringLiteral(" | "))));
        for (auto it = polish.begin(); it != polish.end(); ++it)
            QVERIFY2(sources.contains(it.key()), qPrintable(QStringLiteral("unused: ") + it.key()));
    }

    void polishIsShown()
    {
        CatalogTranslator polish(QStringLiteral(":/tavern/login/i18n/pl.json"));
        QVERIFY(!polish.isEmpty());
        QCoreApplication::installTranslator(&polish);
        auto harness = makeHarness(QStringLiteral("linking"));
        harness->controller->start();
        QTRY_COMPARE_WITH_TIMEOUT(harness->controller->state(), LC::State::Failed, webTimeout);
        // The catalog's own words, not the English ones.
        const QString title = polish.translate(nullptr, "The login did not finish", nullptr, -1);
        const QString message = polish.translate(nullptr,
                                                 "This sign-in is not linked to a Battle.net account yet, so Battle.net will not finish "
                                                 "the login. Link it at account.battle.net in your browser, or log in here with your "
                                                 "e-mail and password.",
                                                 nullptr, -1);
        QVERIFY(!title.isEmpty() && title != QStringLiteral("The login did not finish"));
        QVERIFY(!message.isEmpty() && !message.startsWith(QStringLiteral("This sign-in")));
        QTRY_COMPARE(item(*harness, "panelTitle")->property("text").toString(), title);
        QVERIFY(item(*harness, "panelMessage")->property("text").toString().startsWith(message));
        shot(*harness, QStringLiteral("pl-failed-linking"));
        harness->controller->acknowledge();
        shot(*harness, QStringLiteral("pl-idle-logged-out"));
        harness.reset();
        QCoreApplication::removeTranslator(&polish);
    }

    // --- what Tavern adds to the page (pagestyle.h) ------------------------

    void styleRulesTouchOnlyTheChrome()
    {
        const QString css = login::pageStyleCss(QStringLiteral("Adwaita Sans"));
        QVERIFY(css.contains(QStringLiteral("\"Adwaita Sans\", sans-serif")));
        // Nothing that could hide or change the form: no input, button,
        // form, frame, main or script selector, and display:none only on
        // the chrome.
        for (const char *forbidden : {"input", "button", "form", "iframe", "main", "script", "select", "textarea",
                                      "pointer-events", "visibility", "opacity", "position"})
            QVERIFY2(!css.contains(QLatin1String(forbidden)), forbidden);
        static const QRegularExpression hidden(QStringLiteral("([^}]*)\\{ display: none !important; \\}"));
        QStringList hiddenSelectors;
        for (auto it = hidden.globalMatch(css); it.hasNext();)
            hiddenSelectors.append(it.next().captured(1).trimmed());
        QCOMPARE(hiddenSelectors, QStringList({QStringLiteral("[class*=\"cobrandBackground\"]"),
                                               QStringLiteral("[class*=\"pageContainer\"] > header"),
                                               QStringLiteral("body > footer, [class*=\"pageShell\"] > footer")}));
        // A font name cannot end the rule.
        QVERIFY(!login::pageStyleCss(QStringLiteral("x\"; } body { display: none")).contains(QStringLiteral("display: none; }")));
        QVERIFY(login::pageStyleScript(QStringLiteral("A")).contains(QLatin1String(login::pageStyleId)));
        QVERIFY(login::colorSchemeScript().contains(QStringLiteral("color-scheme: dark")));
    }

    // The page shaped like Battle.net's: its red artwork, blue logo bar and
    // green footer are gone, the card and its blue button are there.
    void pageStyleHidesTheChromeAndKeepsTheForm()
    {
        auto harness = makeHarness(QStringLiteral("styled"));
        QVERIFY(harness->controller->pageStyleEnabled());
        harness->controller->start();
        QVERIFY(waitForPage(*harness));
        const QImage image = harness->view->grabWindow();
        QCOMPARE(pixelsNear(image, QColor(0xe0, 0x10, 0x10)), 0);
        QCOMPARE(pixelsNear(image, QColor(0x20, 0x40, 0xe0)), 0);
        QCOMPARE(pixelsNear(image, QColor(0x10, 0xc0, 0x40)), 0);
        QVERIFY(pixelsNear(image, QColor(0, 0x74, 0xe0), 6) > 2000);
        QVERIFY(pixelsNear(image, QColor(21, 23, 30), 2) > 20000);
        shot(*harness, QStringLiteral("browsing-styled"));
    }

    // Switched off in the settings: the page as the site draws it.
    void pageStyleOffShowsThePageAsItIs()
    {
        auto harness = makeHarness(QStringLiteral("styled"));
        harness->controller->setPageStyleEnabled(false);
        harness->controller->start();
        QVERIFY(waitForPage(*harness));
        const QImage image = harness->view->grabWindow();
        QVERIFY(pixelsNear(image, QColor(0xe0, 0x10, 0x10)) > 5000);
        QVERIFY(pixelsNear(image, QColor(0x20, 0x40, 0xe0)) > 5000);
        QVERIFY(pixelsNear(image, QColor(0, 0x74, 0xe0), 6) > 2000);
        shot(*harness, QStringLiteral("browsing-unstyled"));
    }

    // A page without any of the selectors (Blizzard changed its page): the
    // style matches nothing and the form shows as drawn, never blank.
    void aPageWithoutTheSelectorsIsNeverBlank()
    {
        auto harness = makeHarness(QStringLiteral("form"));
        harness->controller->start();
        QVERIFY(waitForPage(*harness));
        const QImage image = harness->view->grabWindow();
        QVERIFY(pixelsNear(image, QColor(0x16, 0x1a, 0x22), 2) > 20000);
        QVERIFY(pixelsNear(image, QColor(0, 0x74, 0xe0), 6) > 2000);
    }

    // A page whose content security policy refuses inline styles: the
    // style still applies (as a constructed style sheet) and the form
    // still shows.
    void aStrictPolicyStillShowsTheForm()
    {
        auto harness = makeHarness(QStringLiteral("strictcsp"));
        harness->controller->start();
        QVERIFY(waitForPage(*harness));
        const QImage image = harness->view->grabWindow();
        // The page's own <style> is refused too, so the inputs are the
        // browser's; the form's words and fields are drawn either way.
        QVERIFY2(pixelsNear(image, QColor(0xe0, 0x10, 0x10)) == 0,
                 "the style did not reach a page with a strict policy");
        QVERIFY(pixelsNear(image, QColor(0x16, 0x16, 0x1a), 3) < image.width() * image.height());
        shot(*harness, QStringLiteral("browsing-strict-policy"));
    }

    // The page's scrollbar is dark like the window (the colour scheme is
    // always set, style or not).
    void theScrollbarIsDark()
    {
        auto harness = makeHarness(QStringLiteral("styledtall"));
        harness->controller->setPageStyleEnabled(false);
        harness->controller->start();
        QVERIFY(waitForPage(*harness));
        QQuickItem *web = item(*harness, "loginWebView");
        QVERIFY(web);
        const QImage image = harness->view->grabWindow();
        // The scrollbar's track along the view's right edge, below the top.
        const QPointF edge = web->mapToScene(QPointF(web->width() - 6, web->height() / 2));
        const QColor track = image.pixelColor(edge.toPoint());
        QVERIFY2(track.lightness() < 110, qPrintable(track.name()));
        shot(*harness, QStringLiteral("browsing-scrollbar"));
    }

    // --- the real page, once, on request ----------------------------------

    void realLoginPageRenders()
    {
        if (qEnvironmentVariable("TAVERN_LOGIN_REAL") != QLatin1String("1"))
            QSKIP("set TAVERN_LOGIN_REAL=1 (tests/login/run --real) to load the real login page");
        auto harness = std::make_unique<Harness>();
        LC::Options options;
        options.xdgMime = m_fakeMime;
        harness->controller = std::make_unique<LC>(options);
        harness->gameDirectory = newGameDirectory();
        harness->controller->setProfile(profileFor(harness->gameDirectory));
        harness->view = std::make_unique<QQuickView>();
        harness->view->setResizeMode(QQuickView::SizeRootObjectToView);
        harness->view->setInitialProperties({{"controller", QVariant::fromValue(harness->controller.get())}});
        harness->view->setSource(QUrl(QString::fromLatin1(login::loginViewUrl)));
        harness->view->resize(1100, 760);
        harness->view->show();
        harness->controller->start();
        QTRY_VERIFY_WITH_TIMEOUT(harness->controller->currentHost().endsWith(QStringLiteral("battle.net"))
                                     && harness->controller->currentHost() != QStringLiteral("battle.net"),
                                 webTimeout);
        QTest::qWait(6000);
        qInfo().noquote() << "real login page host:" << harness->controller->currentHost()
                          << "secure:" << harness->controller->currentSecure();
        QCOMPARE(harness->controller->state(), LC::State::Browsing);
        QVERIFY(harness->controller->currentSecure());
        QCOMPARE(harness->controller->notice(), LC::Notice::None);
        shot(*harness, QStringLiteral("real-login-page"));
        QVERIFY(!QFileInfo::exists(game::tokenFilePath(harness->gameDirectory)));
    }

    // --- nothing on disk --------------------------------------------------

    void cleanupTestCase()
    {
        // For tests/login/run: every token spelling, to search the output.
        QFile spellings(m_root + QStringLiteral("/testtools/token-spellings.txt"));
        if (spellings.open(QIODevice::WriteOnly))
            for (const QByteArray &token : m_site.allTokenSpellings())
                spellings.write(token + '\n');
        spellings.close();

        // Every file under the test root must be one the tests made on
        // purpose: tokens beside the game directories and their links in
        // them (src/game/tokenplace.h), the shape records,
        // the fake xdg-mime, and Qt's compiled QML cache (code, not session
        // data). Any web storage, cookie, cache or download would show here.
        // One exception, only after an https page (realLoginPageRenders):
        // Chromium's TLS layer opens NSS's shared certificate store
        // ~/.pki/nssdb and creates it, empty, when it does not exist (every
        // Chromium-based browser of the user shares it). tests/login/run
        // checks that it holds no certificate and no key.
        QStringList unexpected;
        const QRegularExpression allowed(QStringLiteral(
            "^(games/\\d+/token|games/\\.\\d+\\.tavern-token|state/tavern/[^/]+\\.json|testtools/.*|cache/[^/]+/qmlcache/[^/]+\\.(qmlc|jsc)"
            "|home/\\.pki/nssdb/(cert9\\.db|key4\\.db|pkcs11\\.txt))$"));
        for (QDirIterator it(m_root, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories); it.hasNext();) {
            const QString relative = QDir(m_root).relativeFilePath(it.next());
            if (!allowed.match(relative).hasMatch())
                unexpected.append(relative);
        }
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected.join(QStringLiteral(", "))));

        // The shape records hold field names, never a token.
        for (const QString &path : std::as_const(m_shapeRecords)) {
            QFile record(path);
            if (!record.open(QIODevice::ReadOnly))
                continue;
            const QByteArray bytes = record.readAll();
            for (const QByteArray &token : m_site.allTokenSpellings())
                QVERIFY2(!bytes.contains(token), qPrintable(path));
        }
    }
};

// `tavern login --callback URI` as the command line will run it.
static int helperMain(int argc, char **argv, const login::CallbackArgument &argument)
{
    QCoreApplication app(argc, argv);
    if (qEnvironmentVariable("TAVERN_LOGIN_HELPER_HOLD") == QLatin1String("1")) {
        std::cout << "argument-taken" << std::endl;
        std::string line;
        std::getline(std::cin, line);
    }
    const login::CallbackCommandResult result = login::runCallbackCommand(argument);
    std::cout << result.sentence.toStdString() << '\n'
              << QJsonDocument(result.json).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    return result.exitCode;
}

int main(int argc, char **argv)
{
    // First, as in the real command: the address leaves argv at once.
    const login::CallbackArgument argument = login::CallbackArgument::extract(argc, argv);
    if (qEnvironmentVariable("TAVERN_LOGIN_HELPER") == QLatin1String("1"))
        return helperMain(argc, argv, argument);
    // `tavern login --dbus-activated`, as a test's private bus starts it.
    if (argc == 3 && std::string_view(argv[1]) == "login" && std::string_view(argv[2]) == "--dbus-activated") {
        QCoreApplication app(argc, argv);
        login::ActivationOptions options;
        options.socketPath = login::callbackSocketPath();
        options.idleMs = 3000;
        QString message;
        const int status = login::runActivatedService(options, &message);
        if (status != 0)
            std::cerr << "dbus-activated: " << message.toStdString() << std::endl;
        return status;
    }
    // Never the session bus of whoever runs the tests: the tests start
    // their own (PrivateBus), and nothing else here may reach one.
    for (const char *name : {"DBUS_SESSION_BUS_ADDRESS", "DBUS_STARTER_ADDRESS", "DBUS_STARTER_BUS_TYPE"})
        qunsetenv(name);

    // The whole run lives in one throwaway directory, set before Qt
    // WebEngine starts so it cannot pick another place for anything.
    std::unique_ptr<QTemporaryDir> owned;
    QString root = qEnvironmentVariable("TAVERN_LOGIN_TEST_ROOT");
    if (root.isEmpty()) {
        owned = std::make_unique<QTemporaryDir>(QStringLiteral("/tmp/tavern-login-test-XXXXXX"));
        root = owned->path();
        qputenv("TAVERN_LOGIN_TEST_ROOT", root.toUtf8());
    }
    for (const char *sub : {"home", "data", "config", "cache", "state", "tmp", "run"})
        QDir().mkpath(root + QLatin1Char('/') + QLatin1String(sub));
    QFile::setPermissions(root + QStringLiteral("/run"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    qputenv("HOME", (root + QStringLiteral("/home")).toUtf8());
    qputenv("XDG_DATA_HOME", (root + QStringLiteral("/data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (root + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (root + QStringLiteral("/state")).toUtf8());
    qputenv("TMPDIR", (root + QStringLiteral("/tmp")).toUtf8());
    qputenv("XDG_RUNTIME_DIR", (root + QStringLiteral("/run")).toUtf8());

    // Nothing reaches the desktop this runs from, whoever starts it
    // (tests/login/run or bin/test): offscreen, Qt Quick's software
    // renderer (so Qt WebEngine composites in software too, with no GPU
    // context, window or shader cache), and none of the session's plugins.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    // Qt WebEngine's GPU side looks for a display of its own (EGL, GLX):
    // without these it finds none and draws nothing outside the process.
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qunsetenv("QT_STYLE_OVERRIDE");
    qunsetenv("QT_IM_MODULE");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    login::prepareProcess();
    QGuiApplication app(argc, argv);
    login::registerQmlTypes();
    TestLogin test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_login.moc"
