// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the window area: the Backend's decisions, the settings model, the
// fake backend's scripts, the Omarchy theme and language, the catalogs, and
// the real QML driven with key and mouse events offscreen. With
// TAVERN_APP_SCREENSHOTS set to a directory, the layout test also saves one
// image per state, per language and per accent there (tests/app/run does
// this); with TAVERN_APP_SCALE=2 the window renders at scale 2.

#include "backend.h"
#include "callouts.h"
#include "fakebackend.h"
#include "fakesite.h"
#include "gameprofile.h"
#include "loginlibrary.h"
#include "settings.h"
#include "settingsfile.h"
#include "tavernrelease.h"
#include "theme.h"
#include "translator.h"
#include "weblogin.h"
#include "window.h"

#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QImage>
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
#include <QAccessible>
#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

using tavern::app::Backend;
using tavern::app::FakeBackend;
using tavern::app::Settings;
using tavern::app::SettingsIssue;
using tavern::app::SettingsValues;
using tavern::app::Theme;
using tavern::app::Translator;

namespace {

// The login library (src/login/loginbridge.h), loaded by main() before the
// application exists, as the program does.
tavern::app::LoginLibrary *loginLibrary = nullptr;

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
        loginTranslator = std::make_unique<Translator>(dir.path() + "/language", loginLibrary->bridge().catalogDirectory());
        QCoreApplication::installTranslator(loginTranslator.get());
        engine = std::make_unique<QQmlEngine>();
        tavern::app::prepareEngine(*engine, backend, *theme, *translator);
        tavern::app::followTranslator(*engine, *loginTranslator);
    }

    ~Fixture()
    {
        object.reset();
        engine.reset();
        QCoreApplication::removeTranslator(translator.get());
        QCoreApplication::removeTranslator(loginTranslator.get());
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
        // Let the layouts place anything that just appeared.
        QTest::qWait(30);
        QQuickItem *target = item(name);
        QVERIFY2(target, name);
        const QPointF centre = target->mapToScene(QPointF(target->width() / 2, target->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, centre.toPoint());
    }
    // QTest::keyClicks exists only for widgets.
    void type(const QString &text)
    {
        for (const QChar c : text)
            QTest::keyClick(window, c.toLatin1());
    }
    // Over the page fade (180 ms) and the popups' transitions.
    void settle() { QTest::qWait(260); }
    bool focused(const char *name) const
    {
        QQuickItem *item = window->activeFocusItem();
        for (; item; item = item->parentItem())
            if (item->objectName() == QLatin1String(name))
                return true;
        return false;
    }
    Settings &settings() { return *backend.settings(); }

    QTemporaryDir dir;
    std::unique_ptr<Theme> theme;
    std::unique_ptr<Translator> translator;
    std::unique_ptr<Translator> loginTranslator;
    FakeBackend backend;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> object;
    QQuickWindow *window = nullptr;
};

// The login of the screenshots: the real login view and
// controller from the login library, on tests/login's fake site, with the
// system browser and xdg-mime replaced by recorders, and a game profile in a
// temporary directory. One per process, shared by every window.
class LoginSite : public QObject {
    Q_OBJECT

public:
    LoginSite()
    {
        if (!site.start() || !dir.isValid())
            qFatal("no fake login site");
        mime = dir.path() + "/xdg-mime";
        writeFile(mime, "#!/bin/sh\n[ \"$1\" = query ] && echo local.tavern.Login.desktop\nexit 0\n");
        QFile::setPermissions(mime, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        for (const char *scheme : {"http", "https", "blizzard-hearthstone", "wtcg"})
            QDesktopServices::setUrlHandler(scheme, this, "open");
    }
    ~LoginSite() override
    {
        for (const char *scheme : {"http", "https", "blizzard-hearthstone", "wtcg"})
            QDesktopServices::unsetUrlHandler(scheme);
    }

    std::optional<tavern::game::GameProfile> profile() const
    {
        auto user = tavern::game::currentGameUser();
        if (!user)
            return std::nullopt;
        QDir().mkpath(dir.path() + "/game");
        auto made = tavern::game::makeGameProfile(dir.path() + "/game", dir.path() + "/home", user.value());
        return made ? std::optional(made.value()) : std::nullopt;
    }

    tavern::test::FakeSite site;
    QTemporaryDir dir;
    QString mime;
    QList<QUrl> opened;

public slots:
    void open(const QUrl &url) { opened.append(url); }
};

LoginSite &loginSite()
{
    static LoginSite site;
    return site;
}

QRectF sceneBox(QQuickItem *item)
{
    return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
}

// The part of a rectangle of `item` that is really on screen: clipped by
// every clipping ancestor (the settings page scrolls).
QRectF visibleBox(QQuickItem *item, const QRectF &rect)
{
    QRectF box = item->mapRectToScene(rect);
    for (QQuickItem *ancestor = item->parentItem(); ancestor; ancestor = ancestor->parentItem())
        if (ancestor->clip())
            box &= sceneBox(ancestor);
    return box;
}

bool insideOverlay(QQuickItem *item)
{
    for (; item; item = item->parentItem())
        if (item->inherits("QQuickOverlay"))
            return true;
    return false;
}

bool isText(QQuickItem *item)
{
    return item->inherits("QQuickText") || item->inherits("QQuickTextEdit") || item->inherits("QQuickTextInput");
}

// Every item that is drawn: visible, not transparent, under the root.
QList<QQuickItem *> drawnItems(QQuickWindow *window)
{
    QList<QQuickItem *> drawn;
    QList<QQuickItem *> pending{window->contentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        if (!item->isVisible() || item->opacity() == 0)
            continue;
        drawn.append(item);
        pending.append(item->childItems());
    }
    return drawn;
}

// Every visible text in the window: none may be cut short or reach past the
// window's edges, in any language. Text scrolled out of view is not shown
// and not checked.
void checkTextFits(QQuickWindow *window, const QString &where)
{
    for (QQuickItem *item : drawnItems(window)) {
        const QVariant truncated = item->property("truncated");
        if (!truncated.isValid() || item->property("text").toString().isEmpty())
            continue;
        const QString text = item->property("text").toString();
        QVERIFY2(!truncated.toBool(), qPrintable(where + ": cut short: " + text));
        const QRectF box = visibleBox(item, QRectF(0, 0, item->width(), item->height()));
        if (box.isEmpty())
            continue;
        QVERIFY2(box.left() >= -0.5 && box.right() <= window->width() + 0.5 && box.top() >= -0.5 &&
                     box.bottom() <= window->height() + 0.5,
                 qPrintable(where + ": outside the window: " + text));
    }
}

// The software renderer repaints only what changed, and a glyph that
// reaches a pixel past its own box (the stem of an "a") leaves that column
// behind when the text is hidden. Qt has no switch to turn partial updates
// off, but a new window size gives a new backing store, painted whole: so
// the window grows by a pixel and goes back before the grab.
QImage grabWholeFrame(QQuickWindow *window)
{
    const QSize size = window->size();
    window->resize(size + QSize(0, 1));
    window->grabWindow();
    window->resize(size);
    return window->grabWindow();
}

// WCAG relative luminance of 8-bit sRGB channels, through a table: the
// contrast check runs it on every pixel under every text.
double luminance(const QColor &color)
{
    static const std::array<double, 256> linear = [] {
        std::array<double, 256> table{};
        for (int i = 0; i < 256; ++i) {
            const double v = i / 255.0;
            table[size_t(i)] = v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4);
        }
        return table;
    }();
    return .2126 * linear[size_t(color.red())] + .7152 * linear[size_t(color.green())] +
           .0722 * linear[size_t(color.blue())];
}

struct ContrastResult {
    QString text;
    double ratio = 0;
    double required = 0;
};

// Whether nothing shown is half way through a transition: every popup in
// the window (dialogs, the shortcut list, tooltips) has finished coming in
// or going, so its item is at full opacity and scale. The Material style
// fades a tooltip in and out over 500 ms (its ToolTip.qml) and grows a
// popup from 0.9; a picture or a contrast measurement taken in between
// reads colours no one sees for long (a tooltip caught half faded measured
// 1.38:1). Popups are the window's only transitions that outlast
// Fixture::settle().
// What is still moving, for the message; empty when the window is at rest.
QString unrest(QQuickWindow *window)
{
    QStringList moving;
    QList<QQuickItem *> pending{window->contentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        if (!item->isVisible())
            continue;
        // Within a thousandth: an enter transition may end a hair short
        // (measured: a dialog left at scale 0.99999999999980593).
        if (item->inherits("QQuickPopupItem") && (item->opacity() < 0.999 || std::abs(item->scale() - 1) > 0.001)) {
            QStringList texts;
            for (QQuickItem *inner : item->childItems())
                for (QQuickItem *leaf : inner->childItems())
                    if (!leaf->property("text").toString().isEmpty())
                        texts << leaf->property("text").toString();
            moving << QString("a popup at opacity %1, scale %2 (%3)")
                          .arg(QString::number(item->opacity(), 'g', 17), QString::number(item->scale(), 'g', 17), texts.join(", "));
        }
        pending.append(item->childItems());
    }
    return moving.join("; ");
}
bool atRest(QQuickWindow *window)
{
    return unrest(window).isEmpty();
}

// The pointer off the window, so no control is hovered and no tooltip
// waits for its delay: Qt Quick hovers again whatever moves under a pointer
// that stays still (a page opening, a scroll), and the next state's layout
// would put some control there.
void parkPointer(QQuickWindow *window)
{
    QTest::mouseMove(window, QPoint(-50, -50));
}

// The contrast of every visible text against what is really drawn behind
// it, read from the rendered window: the texts are hidden, the window is
// grabbed, and each text's colour is compared with every pixel under its
// glyph box. The lowest ratio counts, so a text that crosses a bright part
// of the picture fails even if most of it reads. WCAG AA: 4.5:1, or 3:1
// for large text (24 px, or 18.7 px bold). Disabled controls are exempt, as
// in WCAG. With a popup open only the popup is measured (the rest is dimmed
// on purpose).
QList<ContrastResult> measureContrast(QQuickWindow *window)
{
    // Never mid-fade (atRest); a window that does not come to rest is
    // measured as it is, and the caller's own check names it.
    [[maybe_unused]] const bool rested = QTest::qWaitFor([window] { return atRest(window); }, 3000);
    QList<QQuickItem *> texts;
    bool popup = false;
    for (QQuickItem *item : drawnItems(window)) {
        if (item->inherits("QQuickPopupItem") && item->isVisible())
            popup = true;
        if (isText(item) && !item->property("text").toString().isEmpty() && item->isEnabled())
            texts.append(item);
    }
    if (popup)
        texts.erase(std::remove_if(texts.begin(), texts.end(), [](QQuickItem *item) { return !insideOverlay(item); }),
                    texts.end());

    QList<qreal> opacities;
    for (QQuickItem *item : texts) {
        opacities.append(item->opacity());
        item->setOpacity(0);
    }
    const QImage image = grabWholeFrame(window);
    for (qsizetype i = 0; i < texts.size(); ++i)
        texts[i]->setOpacity(opacities[i]);

    QList<ContrastResult> results;
    // From the sizes: the software renderer's grab does not always carry its
    // device pixel ratio.
    const qreal ratio = qreal(image.width()) / window->width();
    for (QQuickItem *item : texts) {
        const QRectF box = visibleBox(item, item->boundingRect()) & QRectF(0, 0, window->width(), window->height());
        if (box.width() < 1 || box.height() < 1)
            continue;
        const QRect pixels = QRectF(box.x() * ratio, box.y() * ratio, box.width() * ratio, box.height() * ratio)
                                 .toAlignedRect() & image.rect();
        const QColor color = item->property("color").value<QColor>();
        const double ink = luminance(color);
        double worst = 21;
        for (int y = pixels.top(); y <= pixels.bottom(); ++y)
            for (int x = pixels.left(); x <= pixels.right(); ++x) {
                const double ground = luminance(image.pixelColor(x, y));
                worst = std::min(worst, (std::max(ink, ground) + .05) / (std::min(ink, ground) + .05));
            }
        const QFont font = item->property("font").value<QFont>();
        const double pixelSize = font.pixelSize() > 0 ? font.pixelSize() : font.pointSizeF() * 4 / 3;
        const bool large = pixelSize >= 24 || (pixelSize >= 18.66 && font.weight() >= QFont::Bold);
        results.append({QString("%1 (at %2,%3 %4x%5)")
                            .arg(item->property("text").toString())
                            .arg(box.x(), 0, 'f', 0).arg(box.y(), 0, 'f', 0)
                            .arg(box.width(), 0, 'f', 0).arg(box.height(), 0, 'f', 0),
                        worst, large ? 3.0 : 4.5});
    }
    return results;
}

// QML types report class names like "KeyCap_QMLTYPE_12".
bool isQmlType(QQuickItem *item, const char *name)
{
    return QString::fromLatin1(item->metaObject()->className()).startsWith(QLatin1String(name) + "_QML");
}

// Gives the fixture's backend the real login, once.
void attachLogin(Fixture &fixture)
{
    if (fixture.backend.loginProvider())
        return;
    LoginSite &site = loginSite();
    tavern::login::BridgeOptions options;
    options.loginUrl = QUrl(site.site.url("battle", "/next"));
    options.siteDomains = {"battle.localhost"};
    options.identityProviderDomains = {"idp.localhost"};
    options.accountHost = "account.battle.localhost";
    options.allowPlainHttp = true;
    options.callbackSocketPath = site.dir.path() + "/login.socket";
    options.xdgMime = site.mime;
    auto provider = std::make_unique<tavern::app::WebLogin>(loginLibrary->bridge(), options);
    provider->setProfile(site.profile());
    fixture.backend.setLoginProvider(std::move(provider));
}

// The login controller's state by its name (LoginController::State).
bool loginStateIs(Fixture &fixture, const char *name)
{
    QObject *controller = fixture.backend.loginController();
    if (!controller)
        return false;
    const QMetaObject *meta = controller->metaObject();
    return controller->property("state").toInt() == meta->enumerator(meta->indexOfEnumerator("State")).keyToValue(name);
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
        QTest::newRow("setting") << QByteArray(R"({"start": [{"settings": {"values": {"regon": "eu"}}}]})")
                                 << "start, step 1: unknown setting \"regon\"";
        QTest::newRow("setting value") << QByteArray(R"({"start": [{"settings": {"values": {"vsync": "yes"}}}]})")
                                       << "start, step 1: bad value for setting \"vsync\"";
        QTest::newRow("settings field") << QByteArray(R"({"start": [{"settings": {"broken": true}}]})")
                                        << "start, step 1: unknown field \"broken\" in settings";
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

    void accentInkReadsOnTheDarkGround_data()
    {
        QTest::addColumn<QString>("accent");
        QTest::addColumn<bool>("unchanged");
        QTest::newRow("Omarchy yellow") << "#FFD60A" << true;
        QTest::newRow("light lavender") << "#c6d0f5" << true;
        QTest::newRow("dark red") << "#7a1020" << false;
        QTest::newRow("dark blue") << "#1e3a8a" << false;
        QTest::newRow("black") << "#000000" << false;
    }

    void accentInkReadsOnTheDarkGround()
    {
        QFETCH(QString, accent);
        QFETCH(bool, unchanged);
        QTemporaryDir dir;
        QVERIFY(writeFile(dir.path() + "/theme/colors.toml", "accent = \"" + accent.toUtf8() + "\"\n"));
        Theme theme(dir.path());
        QVERIFY(Theme::contrast(theme.accentInk(), Theme::windowColor) >= 4.5);
        QCOMPARE(theme.accentInk() == accent, unchanged);
        // Text on the accent: black or white, whichever reads, never below 4.5.
        QVERIFY(Theme::contrast(theme.accentForeground(), accent) >= 4.5);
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

    void markHasEveryExportItPicks()
    {
        // AppMark picks one of the icon's PNG exports by size and scale; each
        // must be compiled in and be the size its name says.
        const QString mark = QString::fromUtf8(readFile(":/tavern/app/qml/AppMark.qml"));
        QVERIFY(mark.contains("sizes: [32, 64, 128, 256]"));
        for (const int size : {32, 64, 128, 256}) {
            const QImage image(QStringLiteral(":/tavern/app/icons/tavern-%1.png").arg(size));
            QCOMPARE(image.size(), QSize(size, size));
        }
    }

    // ---- Settings: the model behind the settings page

    void commandPrefixIsCheckedLikeAShell_data()
    {
        QTest::addColumn<QString>("prefix");
        QTest::addColumn<int>("problem");
        QTest::addColumn<QString>("detail");
        const int none = int(SettingsIssue::Problem::None), open = int(SettingsIssue::Problem::UnbalancedQuote);
        QTest::newRow("empty") << "" << none << "";
        QTest::newRow("gamescope") << "gamescope -f --" << none << "";
        QTest::newRow("quoted") << "env \"A B=1\" 'x y' mangohud" << none << "";
        QTest::newRow("escaped quote") << "echo \\\" done" << none << "";
        QTest::newRow("open double") << "gamescope \"-f" << open << "\"";
        QTest::newRow("open single") << "it's" << open << "'";
        QTest::newRow("trailing backslash") << "gamescope \\" << open << "\\";
        // Found by fuzz_launchsettings: the window took a prefix the launch then
        // refused. Whatever the launch refuses (a line break, NUL or other
        // control character, quoted or not) is refused here as well.
        const int lineBreak = int(SettingsIssue::Problem::LineBreak);
        QTest::newRow("line break") << "gamescope\n-f" << lineBreak << "";
        QTest::newRow("only a line break") << "\n" << lineBreak << "";
        QTest::newRow("NUL") << QString(QChar(0)) << lineBreak << "";
        QTest::newRow("quoted line break") << "echo 'a\nb'" << lineBreak << "";
    }

    void commandPrefixIsCheckedLikeAShell()
    {
        QFETCH(QString, prefix);
        QFETCH(int, problem);
        QFETCH(QString, detail);
        const SettingsIssue issue = Settings::checkCommandPrefix(prefix);
        QCOMPARE(int(issue.problem), problem);
        QCOMPARE(issue.detail, detail);
    }

    void commandPrefixSplitsIntoWords()
    {
        QCOMPARE(Settings::splitCommandPrefix("env \"A B=1\" 'x y' z\\ w --"),
                 (QStringList{"env", "A B=1", "x y", "z w", "--"}));
        QCOMPARE(Settings::splitCommandPrefix("a \"\" b"), (QStringList{"a", "", "b"}));
        QVERIFY(Settings::splitCommandPrefix("   ").isEmpty());
        // The launch's words (found by fuzz_launchsettings): only spaces and
        // tabs separate words, so a no-break space stays inside one, as at
        // the start of the game.
        QCOMPARE(Settings::splitCommandPrefix(QStringLiteral("a\u00a0b\tc")), (QStringList{QStringLiteral("a\u00a0b"), "c"}));
        QVERIFY(Settings::splitCommandPrefix("gamescope\n-f").isEmpty());
    }

    // Found by fuzz_settings: the prefix was checked as given and kept
    // trimmed, so "gamescope -f\ " (an escaped space at the end) passed and
    // was kept as "gamescope -f\", which the launch refuses. The value kept
    // is now the value checked, in the window and in the settings file.
    void commandPrefixIsCheckedAsKept()
    {
        FakeBackend backend;
        Settings &settings = *backend.settings();
        QVERIFY(settings.change(Settings::Field::CommandPrefix, "  mangohud  ").ok());
        QCOMPARE(settings.values().commandPrefix, QString("mangohud"));
        const SettingsIssue escapedSpace = settings.change(Settings::Field::CommandPrefix, "gamescope -f\\ ");
        QCOMPARE(escapedSpace.problem, SettingsIssue::Problem::UnbalancedQuote);
        QCOMPARE(settings.values().commandPrefix, QString("mangohud"));
        const tavern::app::SettingsFile file =
            tavern::app::parseSettings("{\"commandPrefix\": \"y\\\\\\n\"}", FakeBackend::gameLocales(), "settings.json");
        QVERIFY2(file.unreadable.contains("commandPrefix"), qPrintable(file.unreadable));
    }

    void environmentIsCheckedLineByLine_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<int>("problem");
        QTest::addColumn<int>("line");
        QTest::addColumn<QString>("detail");
        using P = SettingsIssue::Problem;
        QTest::newRow("empty") << "" << int(P::None) << 0 << "";
        QTest::newRow("two") << "DXVK_HUD=fps\nMESA_VK_WSI_PRESENT_MODE=mailbox" << int(P::None) << 0 << "";
        QTest::newRow("comments and blanks") << "# off for now\n\n  A=1  \n#B=2" << int(P::None) << 0 << "";
        QTest::newRow("empty value") << "A=" << int(P::None) << 0 << "";
        QTest::newRow("no equals") << "A=1\nFOO" << int(P::BadVariableLine) << 2 << "FOO";
        QTest::newRow("no name") << "=x" << int(P::BadVariableLine) << 1 << "=x";
        QTest::newRow("bad name") << "1X=2" << int(P::BadVariableName) << 1 << "1X";
        QTest::newRow("space in name") << "MY VAR=2" << int(P::BadVariableName) << 1 << "MY VAR";
        QTest::newRow("reserved") << "A=1\n\nHOME=/tmp" << int(P::ReservedVariable) << 3 << "HOME";
        QTest::newRow("xdg") << "XDG_CONFIG_HOME=/x" << int(P::ReservedVariable) << 1 << "XDG_CONFIG_HOME";
        QTest::newRow("twice") << "A=1\nA=2" << int(P::DuplicateVariable) << 2 << "A";
    }

    void environmentIsCheckedLineByLine()
    {
        QFETCH(QString, text);
        QFETCH(int, problem);
        QFETCH(int, line);
        QFETCH(QString, detail);
        const SettingsIssue issue = Settings::checkEnvironment(text);
        QCOMPARE(int(issue.problem), problem);
        QCOMPARE(issue.line, line);
        QCOMPARE(issue.detail, detail);
    }

    void aValidChangeAppliesAndIsWrittenOnce()
    {
        FakeBackend backend;
        Settings &settings = *backend.settings();
        QSignalSpy changed(&settings, &Settings::changed);
        QVERIFY(settings.change(Settings::Field::Region, "us").ok());
        QCOMPARE(settings.region(), QString("us"));
        QCOMPARE(backend.writtenSettings().size(), 1);
        QCOMPARE(backend.writtenSettings().last().region, QString("us"));
        QCOMPARE(settings.saveState(), Settings::SaveState::Saved);
        QCOMPARE(settings.saveCount(), 1);
        // The same value again changes and writes nothing.
        QVERIFY(settings.change(Settings::Field::Region, "us").ok());
        QCOMPARE(backend.writtenSettings().size(), 1);
        QCOMPARE(changed.count(), 1);
        // Every field, by its type.
        QVERIFY(settings.change(Settings::Field::GameLocale, "plPL").ok());
        QVERIFY(settings.change(Settings::Field::UpdateBeforePlaying, false).ok());
        QVERIFY(settings.change(Settings::Field::GraphicsQuality, int(SettingsValues::GraphicsQuality::High)).ok());
        QVERIFY(settings.change(Settings::Field::FrameRateLimit, 144).ok());
        QVERIFY(settings.change(Settings::Field::VSync, false).ok());
        QVERIFY(settings.change(Settings::Field::CommandPrefix, "  gamescope -f --  ").ok());
        QVERIFY(settings.change(Settings::Field::Environment, "DXVK_HUD=fps").ok());
        QVERIFY(settings.change(Settings::Field::CloseOnLaunch, true).ok());
        QVERIFY(settings.change(Settings::Field::Illustration, "table").ok());
        QVERIFY(settings.change(Settings::Field::Firelight, false).ok());
        QCOMPARE(backend.writtenSettings().size(), 11);
        SettingsValues expected;
        expected.region = "us";
        expected.gameLocale = "plPL";
        expected.updateBeforePlaying = false;
        expected.graphicsQuality = SettingsValues::GraphicsQuality::High;
        expected.frameRateLimit = 144;
        expected.vsync = false;
        expected.commandPrefix = "gamescope -f --";
        expected.environment = "DXVK_HUD=fps";
        expected.closeOnLaunch = true;
        expected.illustration = "table";
        expected.firelight = false;
        QVERIFY(backend.writtenSettings().last() == expected);
    }

    void anInvalidChangeIsRefusedAsAValue()
    {
        FakeBackend backend;
        Settings &settings = *backend.settings();
        using P = SettingsIssue::Problem;
        QCOMPARE(settings.change(Settings::Field::Region, "cn").problem, P::UnknownChoice);
        QCOMPARE(settings.change(Settings::Field::GameLocale, "xxXX").problem, P::UnknownChoice);
        QCOMPARE(settings.change(Settings::Field::GraphicsQuality, 3).problem, P::UnknownChoice);
        QCOMPARE(settings.change(Settings::Field::FrameRateLimit, 75).problem, P::UnknownChoice);
        QCOMPARE(settings.change(Settings::Field::VSync, "yes").problem, P::UnknownChoice);
        QCOMPARE(settings.change(Settings::Field::Illustration, "castle").problem, P::UnknownChoice);
        QSignalSpy issues(&settings, &Settings::issuesChanged);
        const SettingsIssue issue = settings.change(Settings::Field::Environment, "USER=me");
        QCOMPARE(issue.problem, P::ReservedVariable);
        QCOMPARE(settings.environmentIssue(), issue);
        QCOMPARE(issues.count(), 1);
        QVERIFY(settings.values() == SettingsValues{});
        QVERIFY(backend.writtenSettings().isEmpty());
        // A good value clears the field's issue.
        QVERIFY(settings.change(Settings::Field::Environment, "LANG=C").ok());
        QVERIFY(settings.environmentIssue().ok());
        // check() says the same without changing anything.
        QCOMPARE(settings.check(Settings::Field::CommandPrefix, "a 'b").problem, P::UnbalancedQuote);
        QVERIFY(settings.commandPrefixIssue().ok());
    }

    void aFailedWriteKeepsTheValueAndCanBeRetried()
    {
        FakeBackend backend;
        Settings &settings = *backend.settings();
        QCOMPARE(backend.apply({{"settings", QJsonObject{{"failWrites", "disk full"}}}}), QString());
        QVERIFY(settings.change(Settings::Field::Region, "kr").ok());
        QCOMPARE(settings.region(), QString("kr"));
        QCOMPARE(settings.saveState(), Settings::SaveState::Failed);
        QCOMPARE(settings.saveError(), QString("disk full"));
        QVERIFY(!settings.retrySave());
        QCOMPARE(backend.apply({{"settings", QJsonObject{{"failWrites", ""}}}}), QString());
        QVERIFY(settings.retrySave());
        QCOMPARE(settings.saveState(), Settings::SaveState::Saved);
        QCOMPARE(backend.writtenSettings().size(), 1);
        QCOMPARE(backend.writtenSettings().last().region, QString("kr"));
        QVERIFY(!settings.retrySave());
    }

    // The game's own options on the settings page. Each name has
    // its range; null gives the option back to the game; the file keeps
    // them under "game", with names a newer Tavern may add left as they are.
    void gameSettingsAreCheckedAndKept()
    {
        QList<SettingsValues> written;
        Settings settings([&](const SettingsValues &values) { written.append(values); });
        settings.load({}, FakeBackend::gameLocales());
        const auto set = [&settings](const char *name, const QVariant &value) {
            return settings.change(Settings::Field::GameOption, QVariantMap{{"name", name}, {"value", value}});
        };
        QVERIFY(set("soundVolume", 0).ok());
        QVERIFY(set("soundVolume", 100).ok());
        QCOMPARE(set("soundVolume", 101).problem, SettingsIssue::Problem::UnknownChoice);
        QCOMPARE(set("soundVolume", 2.5).problem, SettingsIssue::Problem::UnknownChoice);
        QCOMPARE(set("signatureText", 4).problem, SettingsIssue::Problem::UnknownChoice);
        QCOMPARE(set("streamerMode", 2).problem, SettingsIssue::Problem::UnknownChoice);
        // The switches the game resets at every start are not offered.
        QCOMPARE(set("sound", 0).problem, SettingsIssue::Problem::UnknownChoice);
        QCOMPARE(set("music", 0).problem, SettingsIssue::Problem::UnknownChoice);
        QVERIFY(set("streamerMode", 1).ok());
        QCOMPARE(settings.game().value("streamerMode").toInt(), 1);
        QVERIFY(set("streamerMode", QVariant()).ok());
        QVERIFY(!settings.game().contains("streamerMode"));
        QCOMPARE(settings.change(Settings::Field::WindowSize, "1000x1000").problem, SettingsIssue::Problem::UnknownChoice);
        QVERIFY(settings.change(Settings::Field::WindowSize, "2560x1440").ok());
        QVERIFY(settings.change(Settings::Field::ScreenMode, int(SettingsValues::ScreenMode::Fullscreen)).ok());
        QCOMPARE(settings.change(Settings::Field::ScreenMode, 3).problem, SettingsIssue::Problem::UnknownChoice);
        QVERIFY(settings.change(Settings::Field::LoginPageStyle, false).ok());
        QCOMPARE(written.size(), 7);

        // The file: written, read back the same, unknown names kept.
        SettingsValues values = written.last();
        QJsonObject raw{{"game", QJsonObject{{"futureOption", 7}}}};
        const QJsonObject object = tavern::app::settingsObject(values, raw);
        QCOMPARE(object.value("screenMode").toString(), QString("fullscreen"));
        QCOMPARE(object.value("windowSize").toString(), QString("2560x1440"));
        QCOMPARE(object.value("loginPageStyle").toBool(true), false);
        QCOMPARE(object.value("game").toObject().value("soundVolume").toInt(), 100);
        QCOMPARE(object.value("game").toObject().value("futureOption").toInt(), 7);
        const tavern::app::SettingsFile read =
            tavern::app::parseSettings(QJsonDocument(object).toJson(), FakeBackend::gameLocales(), "settings.json");
        QVERIFY2(read.unreadable.isEmpty(), qPrintable(read.unreadable));
        QVERIFY(read.values == values);
        // A known name with a value Tavern cannot use makes the file
        // unreadable, as any other bad value does.
        QJsonObject bad = object;
        bad.insert("game", QJsonObject{{"musicVolume", 140}});
        QVERIFY(tavern::app::parseSettings(QJsonDocument(bad).toJson(), FakeBackend::gameLocales(), "settings.json")
                    .unreadable.contains("musicVolume"));
        bad = object;
        bad.insert("screenMode", "borderless");
        QVERIFY(!tavern::app::parseSettings(QJsonDocument(bad).toJson(), FakeBackend::gameLocales(), "settings.json")
                     .unreadable.isEmpty());
        // A location must be a path from "/" (found by fuzz_settings: ":x",
        // a Qt resource path, passed as absolute). A NUL is refused too.
        for (const QString &location : {QStringLiteral(":store"), QStringLiteral("relative/store"), QStringLiteral("/a\u0000b")}) {
            bad = object;
            bad.insert("locations", QJsonObject{{"store", location}});
            const tavern::app::SettingsFile refused =
                tavern::app::parseSettings(QJsonDocument(bad).toJson(), FakeBackend::gameLocales(), "settings.json");
            QVERIFY2(refused.unreadable.contains("store"), qPrintable(location));
        }
        // A NUL byte makes the file unreadable (found by fuzz_settings: Qt
        // read a key with one lossily, and the rewritten file no longer read
        // back as the same settings).
        QByteArray withNul = QJsonDocument(object).toJson();
        withNul.insert(withNul.indexOf("\"region\"") + 2, '\0');
        QVERIFY(tavern::app::parseSettings(withNul, FakeBackend::gameLocales(), "settings.json").unreadable.contains("NUL"));
        // So does a byte order mark inside the text (found by fuzz_settings:
        // Qt lists the key "\uFEFFenvironment" as "environment" and finds no
        // value under that name); one at the start of the file is fine.
        QByteArray withMark = QJsonDocument(object).toJson();
        withMark.insert(withMark.indexOf("\"environment\"") + 1, "\xef\xbb\xbf");
        QVERIFY(tavern::app::parseSettings(withMark, FakeBackend::gameLocales(), "settings.json").unreadable.contains("byte order mark"));
        const tavern::app::SettingsFile leading =
            tavern::app::parseSettings("\xef\xbb\xbf" + QJsonDocument(object).toJson(), FakeBackend::gameLocales(), "settings.json");
        QVERIFY2(leading.unreadable.isEmpty(), qPrintable(leading.unreadable));
        QVERIFY(leading.values == values);
        bad = object;
        bad.insert("locations", QJsonObject{{"store", "/home/user/.cache/tavern/store"}});
        QCOMPARE(tavern::app::parseSettings(QJsonDocument(bad).toJson(), FakeBackend::gameLocales(), "settings.json").locations.store,
                 QString("/home/user/.cache/tavern/store"));
    }

    void anUnreadableFileIsNotOverwritten()
    {
        // The defaults are used, and nothing is written
        // until the user asks, so a file the user may still repair survives.
        FakeBackend backend;
        Settings &settings = *backend.settings();
        QCOMPARE(backend.apply({{"settings", QJsonObject{{"unreadable", "settings.json: line 4: bad value"}}}}), QString());
        QCOMPARE(settings.saveState(), Settings::SaveState::Unreadable);
        QVERIFY(settings.values() == SettingsValues{});
        QVERIFY(settings.change(Settings::Field::Region, "us").ok());
        QVERIFY(settings.change(Settings::Field::VSync, false).ok());
        QCOMPARE(settings.region(), QString("us"));
        QVERIFY(backend.writtenSettings().isEmpty());
        QCOMPARE(settings.saveState(), Settings::SaveState::Unreadable);
        QVERIFY(!settings.retrySave());
        QVERIFY(settings.replaceUnreadable());
        QCOMPARE(backend.writtenSettings().size(), 1);
        QCOMPARE(backend.writtenSettings().last().region, QString("us"));
        QCOMPARE(settings.saveState(), Settings::SaveState::Saved);
    }

    void gameLanguagesHaveTheirOwnNames()
    {
        FakeBackend backend;
        const Settings &settings = *backend.settings();
        QCOMPARE(settings.gameLocales().size(), 15);
        QSet<QString> names;
        for (const QString &code : settings.gameLocales()) {
            const QString name = settings.localeName(code);
            QVERIFY2(name != code && !name.isEmpty(), qPrintable(code));
            QVERIFY2(name.at(0) == name.at(0).toUpper(), qPrintable(name));
            names.insert(name);
        }
        QCOMPARE(names.size(), 15);
        QCOMPARE(settings.localeName("deDE"), QString("Deutsch"));
        // Qt's own names already tell the variants apart ("British
        // English", "American English"), so no country is added.
        QVERIFY(settings.localeName("enGB") != settings.localeName("enUS"));
        QVERIFY(settings.localeName("esES") != settings.localeName("esMX"));
        for (const QString &code : settings.gameLocales())
            QVERIFY2(!settings.localeName(code).contains("("), qPrintable(settings.localeName(code)));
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
        QCOMPARE(fixture.text("headline"), QString("Welcome to Tavern"));
        fixture.key(Qt::Key_Space);
        // One press, one install: the focused button and the shortcut do not
        // both fire.
        QCOMPARE(fixture.backend.calls(), QStringList{"install"});
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Cancel"));
        QTRY_VERIFY(fixture.shown("progress"));
        QTRY_VERIFY(fixture.text("progressPercent") != "0%");
        // The login is offered as a button while the install runs.
        QVERIFY(fixture.shown("logInButton"));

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
        fixture.key(Qt::Key_Q, Qt::ControlModifier);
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

    void theMouseAloneReachesEveryAction()
    {
        // Every action is a visible button. From nothing to
        // playing and back, by clicks only.
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        fixture.backend.begin();
        QVERIFY(fixture.load());
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Install"));
        fixture.click("primaryButton");
        QTRY_VERIFY(fixture.shown("logInButton"));
        fixture.click("logInButton");
        QTRY_COMPARE(fixture.backend.loginState(), Backend::LoginState::LoggedIn);
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));
        QVERIFY(fixture.shown("verifyButton"));
        QVERIFY(fixture.shown("logOutButton"));
        QVERIFY(!fixture.shown("logInButton"));
        fixture.click("verifyButton");
        QCOMPARE(fixture.backend.calls().last(), QString("verify"));
        QTRY_COMPARE(fixture.backend.installState(), Backend::InstallState::Installed);
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));
        fixture.click("primaryButton");
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Stop"));
        // Nothing may touch the install or the login under a running game.
        QVERIFY(!fixture.shown("verifyButton"));
        QVERIFY(!fixture.shown("logOutButton"));
        fixture.click("primaryButton");
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));
        fixture.click("logOutButton");
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Log in"));
        QCOMPARE(fixture.backend.calls(), (QStringList{"install", "logIn", "verify", "play", "stop", "logOut"}));
    }

    void shortcutsLiveInTooltipsAndTheListOnly()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.item("primaryButton")->property("toolTipText").toString(), QString("Shortcut: P"));
        QCOMPARE(fixture.item("verifyButton")->property("toolTipText").toString(), QString("Shortcut: V"));
        QCOMPARE(fixture.item("logOutButton")->property("toolTipText").toString(), QString("Shortcut: Shift+L"));
        QCOMPARE(fixture.item("settingsButton")->property("toolTipText").toString(), QString("Shortcut: Ctrl+,"));
        // No key cap is drawn anywhere in the window itself.
        for (QQuickItem *item : drawnItems(fixture.window))
            QVERIFY2(!isQmlType(item, "KeyCap"), "a key cap outside the shortcut list");
        // Hovering shows the tooltip.
        QQuickItem *primary = fixture.item("primaryButton");
        QTest::mouseMove(fixture.window, sceneBox(primary).center().toPoint());
        QTRY_VERIFY(primary->property("hovered").toBool());
        auto tooltipShown = [&fixture] {
            for (QQuickItem *item : drawnItems(fixture.window))
                if (isText(item) && insideOverlay(item) && item->property("text").toString() == "Shortcut: P")
                    return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(tooltipShown(), 3000);
        // And no Quit button: closing is the window's job.
        QVERIFY(!fixture.item("quitButton"));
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
        // Tab moves the focus off the main action; Space then presses the
        // focused button, not the main one.
        fixture.key(Qt::Key_Tab);
        QTRY_VERIFY(!fixture.item("primaryButton")->hasActiveFocus());
        QQuickItem *focused = fixture.window->activeFocusItem();
        QVERIFY(focused && focused->property("isActionButton").toBool());
        fixture.item("verifyButton")->forceActiveFocus(Qt::TabFocusReason);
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
        // The small ? button opens it, its close button closes it.
        fixture.click("shortcutsButton");
        QTRY_VERIFY(fixture.popupOpen("shortcutOverlay"));
        fixture.settle();
        fixture.click("closeShortcutsButton");
        QTRY_VERIFY(fixture.popupGone("shortcutOverlay"));
    }

    void quitDuringAnInstallAsksAndCanConfirm()
    {
        {
            Fixture fixture;
            QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installing"}}}}), QString());
            QVERIFY(fixture.load());
            QSignalSpy quit(fixture.engine.get(), &QQmlEngine::quit);
            // The window's close button asks.
            QVERIFY(!fixture.window->close());
            QTRY_VERIFY(fixture.popupOpen("quitDialog"));
            QCOMPARE(fixture.text("quitBody"), QString("Tavern is installing the game. Quitting stops the install."));
            fixture.key(Qt::Key_Return);
            QCOMPARE(quit.count(), 1);
        }
        // Stay, by mouse, keeps Tavern open. (One window at a time: two
        // windows' application shortcuts would be ambiguous.)
        Fixture second;
        QCOMPARE(second.backend.apply({{"set", QJsonObject{{"install", "Verifying"}}}}), QString());
        QVERIFY(second.load());
        QSignalSpy quitSecond(second.engine.get(), &QQmlEngine::quit);
        second.key(Qt::Key_Q, Qt::ControlModifier);
        QTRY_VERIFY(second.popupOpen("quitDialog"));
        second.settle();
        second.click("stayButton");
        QTRY_VERIFY(second.popupGone("quitDialog"));
        QCOMPARE(quitSecond.count(), 0);
        QVERIFY(second.window->isVisible());
    }

    void aCheckShowsItsProgressAfterAMoment()
    {
        // A check of the files that ends at once never shows its
        // card; one that takes longer shows the files counted, then the
        // bytes read, in the card a download uses, and a stop hides it.
        Fixture fixture;
        QVERIFY(fixture.load());
        const QJsonObject installed{{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Stopped"},
                                    {"installedVersion", "37.0.2.256589"}, {"availableVersion", "37.0.2.256589"},
                                    {"bytesDone", 0}, {"bytesTotal", 0}, {"filesDone", 0}, {"filesTotal", 0},
                                    {"bytesPerSecond", 0}, {"progressStage", "Transfer"}};
        QCOMPARE(fixture.backend.apply({{"set", installed}}), QString());
        QQuickItem *card = fixture.item("progress");
        QVERIFY(card);
        int appeared = 0;
        connect(card, &QQuickItem::visibleChanged, this, [&] { appeared += card->isVisible() ? 1 : 0; });
        auto checking = [&installed](qint64 filesDone, const char *stage) {
            QJsonObject set = installed;
            set["install"] = "Verifying";
            set["filesDone"] = double(filesDone);
            set["filesTotal"] = 5408;
            set["progressStage"] = stage;
            return QJsonObject{{"set", set}};
        };
        // The first frames after the window appears, out of the way.
        QTest::qWait(500);
        // Done in 150 ms: nothing to see.
        QElapsedTimer quick;
        quick.start();
        QCOMPARE(fixture.backend.apply(checking(5408, "Checking")), QString());
        QTest::qWait(150);
        QCOMPARE(fixture.backend.apply({{"set", installed}}), QString());
        const qint64 lasted = quick.elapsed();
        QTest::qWait(600);
        QVERIFY2(lasted < 400, qPrintable(QString("the quick check lasted %1 ms").arg(lasted)));
        QCOMPARE(appeared, 0);
        // A longer one.
        QCOMPARE(fixture.backend.apply(checking(0, "Checking")), QString());
        QVERIFY(!fixture.shown("progress"));
        QTRY_VERIFY(fixture.shown("progress"));
        QCOMPARE(fixture.backend.apply(checking(3210, "Checking")), QString());
        QTRY_COMPARE(fixture.text("progressFirstLine"), QString("Checking files… 3,210 of 5,408"));
        QVERIFY(!fixture.shown("progressSecondLine"));
        QCOMPARE(fixture.text("progressPercent"), QString("59%"));
        QJsonObject reading = checking(3206, "Hashing").value("set").toObject();
        reading["bytesDone"] = 6e9;
        reading["bytesTotal"] = 13245055500.0;
        reading["bytesPerSecond"] = 1.4e9;
        QCOMPARE(fixture.backend.apply({{"set", reading}}), QString());
        QTRY_COMPARE(fixture.text("progressFirstLine"), QString("Checking files… 3,206 of 5,408"));
        QCOMPARE(fixture.text("progressSecondLine"), QString("6.0 GB of 13.2 GB"));
        QCOMPARE(fixture.text("progressPercent"), QString("45%"));
        QCOMPARE(fixture.text("progressTimeLeft"), QString("About 6 s left"));
        // Cancel stays the main action the whole time.
        QCOMPARE(fixture.backend.primaryAction(), Backend::Action::Cancel);
        QCOMPARE(fixture.backend.apply({{"set", installed}}), QString());
        QTRY_VERIFY(!fixture.shown("progress"));
        QCOMPARE(appeared, 1);
    }

    void errorIsShownWithItsRemedy()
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
        QCOMPARE(fixture.text("errorAdvice"), QString("Check your internet connection, then try again."));
        // The main button is the retry; the engine's message waits behind
        // "Show details".
        QCOMPARE(fixture.text("primaryButton"), QString("Try again"));
        QVERIFY(!fixture.shown("errorFixButton"));
        QVERIFY(!fixture.shown("errorMessage"));
        fixture.click("errorDetailsButton");
        QTRY_VERIFY(fixture.shown("errorMessage"));
        QVERIFY(fixture.text("errorMessage").contains("level3.blizzard.com"));
        QCOMPARE(fixture.text("errorDetailsButton"), QString("Hide details"));
        fixture.key(Qt::Key_Escape);
        QTRY_VERIFY(!fixture.shown("errorPanel"));
        QCOMPARE(fixture.text("primaryButton"), QString("Install"));
        // Try again runs the same action.
        fixture.click("primaryButton");
        QTRY_VERIFY(fixture.shown("errorPanel"));
        QVERIFY(!fixture.shown("errorMessage"));
        fixture.click("dismissErrorButton");
        QTRY_VERIFY(!fixture.shown("errorPanel"));
        QCOMPARE(fixture.backend.calls(), (QStringList{"install", "install"}));
    }

    void damagedFilesOfferACheck()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}},
                                        {"error", QJsonObject{{"kind", "Damaged"}, {"message", "base-global-0.unity3d: MD5 mismatch"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.text("primaryButton"), QString("Play"));
        QCOMPARE(fixture.text("errorFixButton"), QString("Check files"));
        fixture.click("errorFixButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"verify"});
        QTRY_VERIFY(!fixture.shown("errorPanel"));
    }

    void anUnsupportedVersionOffersTheNewerTavern()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}},
                                        {"error", QJsonObject{{"kind", "Unsupported"}, {"message", "Bin/Hearthstone_Data/Managed: a new import"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.text("errorTitle"), QString("This game version needs a newer Tavern."));
        QCOMPARE(fixture.text("errorAdvice"), QString("Your installed game was not changed."));
        QCOMPARE(fixture.text("errorFixButton"), QString("Get the newer Tavern"));
        fixture.click("errorFixButton");
        QCOMPARE(fixture.backend.openedAddresses(), QList<QUrl>{fixture.backend.releasesPage()});
        QVERIFY(fixture.backend.releasesPage().toString().endsWith("/releases/latest"));
    }

    void aFailedStartOffersTheSettings()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}},
                                        {"error", QJsonObject{{"kind", "Launch"}, {"message", "gamescope: not found"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.text("primaryButton"), QString("Try again"));
        QCOMPARE(fixture.text("errorFixButton"), QString("Open settings"));
        fixture.click("errorFixButton");
        QTRY_VERIFY(fixture.shown("settingsPage"));
        QTRY_VERIFY(!fixture.shown("mainPage"));
    }

    void settingsByMouseAlone()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.item("illustrationImage")->property("source").toUrl().fileName(), QString("fireside.png"));
        fixture.click("settingsButton");
        QTRY_VERIFY(fixture.shown("settingsPage"));
        fixture.settle();
        QCOMPARE(fixture.text("saveStatusText"), QString("Changes are saved as you make them"));

        fixture.click("regionChoice-us");
        QCOMPARE(fixture.settings().region(), QString("us"));
        QCOMPARE(fixture.text("saveStatusText"), QString("Saved"));
        QVERIFY(!fixture.shown("qualityWarning"));
        reveal(fixture, qPrintable(QString("qualityChoice-%1").arg(int(SettingsValues::GraphicsQuality::High))));
        fixture.click(qPrintable(QString("qualityChoice-%1").arg(int(SettingsValues::GraphicsQuality::High))));
        QCOMPARE(fixture.settings().graphicsQuality(), int(SettingsValues::GraphicsQuality::High));
        QTRY_VERIFY(fixture.shown("qualityWarning"));
        for (const char *name : {"updateBeforePlayingSwitch", "vsyncSwitch"}) {
            reveal(fixture, name);
            fixture.click(name);
        }
        QVERIFY(!fixture.settings().updateBeforePlaying());
        QVERIFY(!fixture.settings().vsync());
        reveal(fixture, "closeOnLaunchSwitch");
        fixture.click("closeOnLaunchSwitch");
        QVERIFY(fixture.settings().closeOnLaunch());
        reveal(fixture, "illustration-table");
        fixture.click("illustration-table");
        QCOMPARE(fixture.settings().illustration(), QString("table"));
        reveal(fixture, "firelightSwitch");
        fixture.click("firelightSwitch");
        QVERIFY(!fixture.settings().firelight());
        // The language list opens by mouse and an entry is clicked.
        reveal(fixture, "localeChoice");
        fixture.click("localeChoice");
        QQuickItem *entry = nullptr;
        auto findEntry = [&] {
            for (QQuickItem *item : drawnItems(fixture.window))
                if (isText(item) && insideOverlay(item) && item->property("text").toString() == "Fran\u00e7ais")
                    entry = item;
            return entry != nullptr;
        };
        QTRY_VERIFY(findEntry());
        fixture.settle();
        QTest::mouseClick(fixture.window, Qt::LeftButton, Qt::NoModifier, sceneBox(entry).center().toPoint());
        QTRY_COMPARE(fixture.settings().gameLocale(), QString("frFR"));
        QCOMPARE(fixture.backend.writtenSettings().size(), 8);

        fixture.click("backButton");
        QTRY_VERIFY(fixture.shown("mainPage"));
        QTRY_COMPARE(fixture.item("illustrationImage")->property("source").toUrl().fileName(), QString("table.png"));
        QCOMPARE(fixture.text("versionLine").contains("Americas"), true);
    }

    void settingsByKeyboardAlone()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        QTRY_VERIFY(fixture.focused("backButton"));

        // Tab walks every control of the page, each scrolled into view when
        // it gets the focus.
        const QStringList expected{
            "regionChoice-eu", "regionChoice-us", "regionChoice-kr", "localeChoice", "updateBeforePlayingSwitch",
            "screenModeChoice-0", "screenModeChoice-1", "screenModeChoice-2", "windowSizeChoice",
            "qualityChoice-0", "qualityChoice-1", "qualityChoice-2", "frameRateChoice", "vsyncSwitch",
            "soundVolumeSlider", "musicVolumeSlider", "effectsVolumeSlider", "dialogueVolumeSlider", "ambienceVolumeSlider",
            "monoSoundChoice--1", "monoSoundChoice-1", "monoSoundChoice-0", "backgroundSoundChoice-0",
            "screenShakeChoice-1", "streamerModeChoice-1", "signatureTextChoice", "narrativeAutoplayChoice-0",
            "commandPrefixField", "environmentField", "closeOnLaunchSwitch", "loginPageStyleSwitch", "illustration-fireside",
            "illustration-hearth", "illustration-table", "firelightSwitch"};
        QStringList seen;
        QQuickItem *flick = fixture.item("settingsFlick");
        for (int step = 0; step < 100; ++step) {
            fixture.key(Qt::Key_Tab);
            QTest::qWait(10);
            for (const QString &name : expected)
                if (fixture.focused(qPrintable(name)) && !seen.contains(name)) {
                    seen.append(name);
                    QQuickItem *item = fixture.item(qPrintable(name));
                    const QRectF box = sceneBox(item);
                    const QRectF view = sceneBox(flick);
                    QVERIFY2(box.top() >= view.top() - 1 && box.bottom() <= view.bottom() + 1,
                             qPrintable(name + " has the focus but is out of view"));
                }
        }
        for (const QString &name : expected)
            QVERIFY2(seen.contains(name), qPrintable("Tab never reaches " + name));

        // And Space, arrows and typing operate them.
        auto focusOn = [&](const char *name) {
            for (int step = 0; step < 100 && !fixture.focused(name); ++step)
                fixture.key(Qt::Key_Tab);
            QVERIFY2(fixture.focused(name), name);
        };
        focusOn("regionChoice-kr");
        fixture.key(Qt::Key_Space);
        QCOMPARE(fixture.settings().region(), QString("kr"));
        focusOn("localeChoice");
        fixture.key(Qt::Key_Down);
        QCOMPARE(fixture.settings().gameLocale(), QString("esES"));
        focusOn("updateBeforePlayingSwitch");
        fixture.key(Qt::Key_Space);
        QVERIFY(!fixture.settings().updateBeforePlaying());
        focusOn("frameRateChoice");
        fixture.key(Qt::Key_Down);
        QCOMPARE(fixture.settings().frameRateLimit(), 30);
        focusOn("commandPrefixField");
        fixture.type("mangohud");
        fixture.key(Qt::Key_Tab);
        QCOMPARE(fixture.settings().commandPrefix(), QString("mangohud"));
        QVERIFY(fixture.focused("environmentField"));
        fixture.type("DXVK_HUD=fps");
        fixture.key(Qt::Key_Tab);
        QCOMPARE(fixture.settings().environment(), QString("DXVK_HUD=fps"));
        // A ? typed into a field is text, not the shortcut list.
        focusOn("commandPrefixField");
        fixture.type("?");
        fixture.settle();
        QVERIFY(!fixture.popupOpen("shortcutOverlay"));
        QCOMPARE(fixture.item("commandPrefixField")->property("text").toString(), QString("mangohud?"));
        fixture.key(Qt::Key_Backspace);
        fixture.key(Qt::Key_Tab);
        focusOn("illustration-hearth");
        fixture.key(Qt::Key_Space);
        QCOMPARE(fixture.settings().illustration(), QString("hearth"));
        // Typing a letter in a field is text, never a shortcut.
        QVERIFY(fixture.backend.calls().isEmpty());
        QCOMPARE(fixture.backend.writtenSettings().size(), 7);

        fixture.key(Qt::Key_Escape);
        QTRY_VERIFY(fixture.shown("mainPage"));
        QTRY_VERIFY(fixture.item("primaryButton")->hasActiveFocus());
    }

    // A volume slider, by keyboard and by mouse. A drag writes
    // once, when it is let go; the round button gives the volume back to
    // the game.
    void volumeSlidersWriteOnceAndCanBeGivenBack()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        fixture.settle();
        reveal(fixture, "musicVolumeSlider");
        QCOMPARE(fixture.text("musicVolumeValue"), QString("Game decides"));
        QVERIFY(!fixture.item("musicVolumeReset")->isEnabled());

        fixture.item("musicVolumeSlider")->forceActiveFocus(Qt::TabFocusReason);
        fixture.key(Qt::Key_Left);
        QCOMPARE(fixture.settings().game().value("musicVolume").toInt(), 95);
        QCOMPARE(fixture.text("musicVolumeValue"), QString("95%"));
        const qsizetype writes = fixture.backend.writtenSettings().size();

        // A drag from the slider's middle to its first quarter: one write.
        QQuickItem *slider = fixture.item("musicVolumeSlider");
        const QPointF from = slider->mapToScene(QPointF(slider->width() / 2, slider->height() / 2));
        const QPointF to = slider->mapToScene(QPointF(slider->width() * 0.25, slider->height() / 2));
        QTest::mousePress(fixture.window, Qt::LeftButton, Qt::NoModifier, from.toPoint());
        for (int step = 1; step <= 10; ++step)
            QTest::mouseMove(fixture.window, (from + (to - from) * step / 10.0).toPoint(), 10);
        QTest::mouseRelease(fixture.window, Qt::LeftButton, Qt::NoModifier, to.toPoint());
        QTRY_COMPARE(fixture.backend.writtenSettings().size(), writes + 1);
        const int dragged = fixture.settings().game().value("musicVolume").toInt();
        QVERIFY2(dragged >= 10 && dragged <= 35, qPrintable(QString::number(dragged)));
        QCOMPARE(dragged % 5, 0);

        fixture.click("musicVolumeReset");
        QVERIFY(!fixture.settings().game().contains("musicVolume"));
        QCOMPARE(fixture.text("musicVolumeValue"), QString("Game decides"));
    }

    void settingsSayWhatTheyRefuse()
    {
        Fixture fixture;
        QVERIFY(fixture.load());
        fixture.click("settingsButton");
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "commandPrefixField");
        fixture.click("commandPrefixField");
        fixture.type("gamescope \"-f");
        // Said while typing, and not written when the field is left.
        QTRY_VERIFY(fixture.shown("commandPrefixProblem"));
        QCOMPARE(fixture.text("commandPrefixProblem"),
                 QString("A quote (\") is opened but never closed. Not saved until it is fixed."));
        fixture.key(Qt::Key_Tab);
        QVERIFY(fixture.settings().commandPrefix().isEmpty());
        QVERIFY(fixture.backend.writtenSettings().isEmpty());
        QVERIFY(fixture.shown("commandPrefixProblem"));

        fixture.type("HOME=/tmp");
        fixture.key(Qt::Key_Tab);
        QTRY_VERIFY(fixture.shown("environmentProblem"));
        QCOMPARE(fixture.text("environmentProblem"),
                 QString("Line 1: Tavern sets HOME for the game itself. Not saved until it is fixed."));
        QVERIFY(fixture.backend.writtenSettings().isEmpty());

        fixture.item("commandPrefixField")->setProperty("text", "gamescope -f --");
        QMetaObject::invokeMethod(fixture.item("commandPrefixField"), "editingFinished");
        QTRY_VERIFY(!fixture.shown("commandPrefixProblem"));
        QCOMPARE(fixture.settings().commandPrefix(), QString("gamescope -f --"));
        QCOMPARE(fixture.backend.writtenSettings().size(), 1);
    }

    void settingsSayWhenTheyAreNotSaved()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"settings", QJsonObject{{"failWrites", "cannot replace settings.json: No space left on device"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.click("settingsButton");
        QTRY_VERIFY(fixture.shown("settingsPage"));
        fixture.settle();
        QVERIFY(!fixture.shown("saveFailedNotice"));
        fixture.click("regionChoice-us");
        QCOMPARE(fixture.settings().region(), QString("us"));
        QTRY_VERIFY(fixture.shown("saveFailedNotice"));
        QCOMPARE(fixture.text("saveStatusText"), QString("Not saved"));
        fixture.click("saveFailedNoticeDetails");
        QCOMPARE(fixture.backend.apply({{"settings", QJsonObject{{"failWrites", ""}}}}), QString());
        fixture.click("saveFailedNoticeAction");
        QTRY_VERIFY(!fixture.shown("saveFailedNotice"));
        QCOMPARE(fixture.text("saveStatusText"), QString("Saved"));
        QCOMPARE(fixture.backend.writtenSettings().size(), 1);
    }

    void anUnreadableSettingsFileWaitsForTheUser()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"settings", QJsonObject{{"unreadable", "settings.json: line 4: bad value"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.click("settingsButton");
        QTRY_VERIFY(fixture.shown("settingsPage"));
        fixture.settle();
        QVERIFY(fixture.shown("unreadableNotice"));
        QCOMPARE(fixture.text("saveStatusText"), QString("Not saving"));
        fixture.click("regionChoice-kr");
        QCOMPARE(fixture.settings().region(), QString("kr"));
        QVERIFY(fixture.backend.writtenSettings().isEmpty());
        fixture.click("unreadableNoticeAction");
        QTRY_VERIFY(!fixture.shown("unreadableNotice"));
        QCOMPARE(fixture.backend.writtenSettings().size(), 1);
        QCOMPARE(fixture.backend.writtenSettings().last().region, QString("kr"));
    }

    // The first run: the page stands where the main page does,
    // nothing else can be done, and its buttons (and Enter) are the way on.
    void theFirstRunAsksForTheFolderFirst()
    {
        Fixture fixture;
        const QJsonObject ready{{"firstRun", true}, {"candidate", "~/Games/Tavern"}, {"neededBytes", 13244402431.0},
                                {"downloadBytes", 802629559.0}, {"freeBytes", 312400000000.0}};
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "NotInstalled"}}}, {"folder", ready}}), QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QVERIFY(fixture.shown("firstRunPage"));
        QVERIFY(!fixture.shown("mainPage"));
        QVERIFY(fixture.backend.allowedActions().isEmpty());
        QCOMPARE(fixture.backend.primaryAction(), Backend::Action::None);
        // The keys of the main page do nothing; the settings do not open.
        fixture.key(Qt::Key_I);
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        fixture.settle();
        QVERIFY(!fixture.shown("settingsPage"));
        QVERIFY(fixture.backend.calls().isEmpty());
        // What it says: the folder, the room it needs and the room there is.
        QCOMPARE(fixture.text("folderCardPath"), QString("~/Games/Tavern"));
        QVERIFY2(fixture.text("folderCardSpace").contains("14"), qPrintable(fixture.text("folderCardSpace")));
        QVERIFY2(fixture.text("folderCardSpace").contains("312"), qPrintable(fixture.text("folderCardSpace")));
        QVERIFY(fixture.focused("firstRunButton"));
        fixture.key(Qt::Key_Return);
        QCOMPARE(fixture.backend.calls(), QStringList{"chooseFolder"});
        // A refusal: the button cannot be pressed, and Enter does nothing.
        QJsonObject refused = ready;
        refused.insert("candidate", "~/Documents");
        refused.insert("finding", "Foreign");
        QCOMPARE(fixture.backend.apply({{"folder", refused}}), QString());
        fixture.settle();
        QVERIFY(fixture.shown("folderCheck"));
        QVERIFY(!fixture.item("firstRunButton")->isEnabled());
        fixture.key(Qt::Key_Return);
        fixture.click("firstRunButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"chooseFolder"});
        // A link to elsewhere offers the real place, which is looked at.
        refused.insert("finding", "ThroughLink");
        refused.insert("real", "/mnt/games/Tavern");
        QCOMPARE(fixture.backend.apply({{"folder", refused}}), QString());
        fixture.settle();
        QVERIFY(fixture.text("folderCheckSentence").contains("/mnt/games/Tavern"));
        fixture.click("folderCheckUseRealPath");
        QCOMPARE(fixture.backend.calls(), (QStringList{"chooseFolder", "checkFolder"}));
        // A warning is the person's to accept: the button says so.
        QJsonObject tight = ready;
        tight.insert("warning", "LittleRoom");
        tight.insert("freeBytes", 13600000000.0);
        QCOMPARE(fixture.backend.apply({{"folder", tight}}), QString());
        fixture.settle();
        QCOMPARE(fixture.text("firstRunButton"), fixture.tr("Continue anyway"));
        fixture.click("firstRunButton");
        QCOMPARE(fixture.backend.calls().last(), QString("chooseFolder"));
        // Chosen: the main page comes.
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{}}}), QString());
        fixture.settle();
        QVERIFY(fixture.shown("mainPage"));
        QVERIFY(!fixture.shown("firstRunPage"));
        QVERIFY(fixture.backend.allows(Backend::Action::Install));
    }

    void anEarlierInstallIsOfferedToKeep()
    {
        Fixture fixture;
        // Found in the place earlier versions used; the proposal is the
        // visible folder, looked at but not shown while the offer stands.
        const QJsonObject found{{"firstRun", true}, {"candidate", "~/Games/Tavern"}, {"found", true},
                                {"foundFolder", "~/.local/share/tavern"}, {"foundVersion", "37.0.2.256589"}, {"foundLogin", true},
                                {"neededBytes", 13244402431.0}, {"downloadBytes", 802629559.0}, {"freeBytes", 312400000000.0}};
        QCOMPARE(fixture.backend.apply({{"folder", found}}), QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QCOMPARE(fixture.text("firstRunHeadline"), fixture.tr("Hearthstone is already here"));
        QVERIFY(fixture.shown("foundCard"));
        QVERIFY(!fixture.shown("folderCard"));
        QCOMPARE(fixture.text("firstRunButton"), fixture.tr("Keep using it"));
        QVERIFY(fixture.shown("chooseOtherButton"));
        fixture.key(Qt::Key_Return);
        QCOMPARE(fixture.backend.calls(), QStringList{"keepFound"});
        // A move from the first run shows its progress, and a copy can be
        // stopped.
        QJsonObject moving = found;
        moving.insert("moving", true);
        moving.insert("moveCopies", true);
        moving.insert("moveStage", "Copying");
        moving.insert("moveDone", 5320000000.0);
        moving.insert("moveTotal", 13290000000.0);
        QCOMPARE(fixture.backend.apply({{"folder", moving}}), QString());
        fixture.settle();
        QVERIFY(fixture.shown("firstRunProgress"));
        QVERIFY(!fixture.shown("firstRunButton"));
        QVERIFY(fixture.backend.quitNeedsConfirmation());
        fixture.click("firstRunCancel");
        QCOMPARE(fixture.backend.calls().last(), QString("cancelMove"));
    }

    void theFolderMovesFromTheSettings()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "folderSection");
        QCOMPARE(fixture.text("currentFolder"), QString("~/Games/Tavern"));
        QVERIFY(fixture.item("moveFolderButton")->isEnabled());
        QVERIFY(!fixture.shown("moveNotNow"));
        // A target looked at: "Move here" starts the move.
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{{"purpose", "Move"}, {"candidate", "/run/media/user/Games/Tavern"},
                                                               {"neededBytes", 13290000000.0}, {"freeBytes", 980000000000.0}}}}),
                 QString());
        fixture.settle();
        reveal(fixture, "moveHereButton");
        QVERIFY(fixture.text("moveSpace").contains("13"));
        fixture.click("moveHereButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"moveFolder"});
        // Not while the game runs.
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"game", "Running"}}}}), QString());
        fixture.settle();
        reveal(fixture, "folderSection");
        QVERIFY(!fixture.item("moveFolderButton")->isEnabled());
        QVERIFY(fixture.shown("moveNotNow"));
        QVERIFY(!fixture.item("moveHereButton")->isEnabled());
        fixture.click("moveHereButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"moveFolder"});
    }

    // Before a move the folder card says in one sentence what stays
    // where it is because it is not Tavern's (up to three names, then how
    // many more), and the result says it again.
    void theMoveSaysWhatStays()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        QJsonObject target{{"current", "~/games"}, {"purpose", "Move"}, {"candidate", "~/gamez"}, {"kept", QJsonArray{"bliz"}},
                           {"neededBytes", 0}, {"freeBytes", 980000000000.0}};
        QCOMPARE(fixture.backend.apply({{"folder", target}}), QString());
        fixture.settle();
        reveal(fixture, "moveStays");
        QCOMPARE(fixture.text("moveStays"), fixture.tr("%1 is not Tavern's and stays in %2.").arg("bliz", "~/games"));
        QCOMPARE(fixture.text("moveStays"), QString("bliz is not Tavern's and stays in ~/games."));
        QVERIFY(fixture.shown("moveHereButton"));
        target.insert("kept", QJsonArray{"bliz", "music", "notes.txt", "photos", "Projects"});
        QCOMPARE(fixture.backend.apply({{"folder", target}}), QString());
        fixture.settle();
        QCOMPARE(fixture.text("moveStays"), QString("bliz, music, notes.txt and 2 more are not Tavern's and stay in ~/games."));
        // A name that looks like markup is shown as it is.
        target.insert("kept", QJsonArray{"<b>bold</b>"});
        QCOMPARE(fixture.backend.apply({{"folder", target}}), QString());
        fixture.settle();
        QCOMPARE(fixture.item("moveStays")->property("textFormat").toInt(), int(Qt::PlainText));
        // Nothing of the person's: no sentence.
        target.remove("kept");
        QCOMPARE(fixture.backend.apply({{"folder", target}}), QString());
        fixture.settle();
        QVERIFY(!fixture.shown("moveStays"));
        // The result names what stayed, and where.
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{{"current", "~/gamez"}, {"moved", true}, {"movedKept", QJsonArray{"bliz"}},
                                                               {"movedFrom", "~/games"}}}}),
                 QString());
        fixture.settle();
        reveal(fixture, "moveDoneStays");
        QCOMPARE(fixture.text("moveDone"), QString("Moved. Tavern's files are now in ~/gamez."));
        QCOMPARE(fixture.text("moveDoneStays"), QString("bliz is not Tavern's and stayed in ~/games."));
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{{"current", "~/gamez"}, {"moved", true}}}}), QString());
        fixture.settle();
        QCOMPARE(fixture.text("moveDone"), QString("Moved. Everything is now in ~/gamez."));
        QVERIFY(!fixture.shown("moveDoneStays"));
    }

    // A folder refused as it is, whose new subfolder passed the same
    // check, offers that subfolder as a button; pressing it looks at it, and
    // the flow goes on as for any folder (the confirmation stays).
    void aRefusedFolderOffersTheFolderInside()
    {
        Fixture fixture;
        const QJsonObject refused{{"firstRun", true}, {"candidate", "~/Documents"}, {"finding", "Foreign"},
                                  {"suggestion", "~/Documents/Tavern"}, {"suggestionPath", "/home/user/Documents/Tavern"},
                                  {"neededBytes", 13244402431.0}, {"downloadBytes", 802629559.0}, {"freeBytes", 312400000000.0}};
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "NotInstalled"}}}, {"folder", refused}}), QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QVERIFY(fixture.shown("folderCheckUseSuggestion"));
        QCOMPARE(fixture.text("folderCheckUseSuggestion"), fixture.tr("Use %1").arg("~/Documents/Tavern"));
        QVERIFY(!fixture.item("firstRunButton")->isEnabled());
        QVERIFY(fixture.backend.calls().isEmpty());
        fixture.click("folderCheckUseSuggestion");
        QCOMPARE(fixture.backend.calls(), QStringList{"checkFolder"});
        // No suggestion: no button.
        QJsonObject plain = refused;
        plain.remove("suggestion");
        plain.remove("suggestionPath");
        QCOMPARE(fixture.backend.apply({{"folder", plain}}), QString());
        fixture.settle();
        QVERIFY(!fixture.shown("folderCheckUseSuggestion"));
        // A move's target, the same way.
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}},
                                        {"folder", QJsonObject{{"current", "~/games"}, {"purpose", "Move"}, {"candidate", "~/gamez"},
                                                               {"finding", "NotEmpty"}, {"suggestion", "~/gamez/Tavern"},
                                                               {"suggestionPath", "/home/user/gamez/Tavern"}}}}),
                 QString());
        fixture.settle();
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "moveForgetButton");
        QVERIFY(!fixture.shown("moveHereButton"));
        QVERIFY(fixture.shown("moveCheckUseSuggestion"));
        fixture.click("moveCheckUseSuggestion");
        QCOMPARE(fixture.backend.calls().last(), QString("checkFolder"));
    }

    // What the button asks for: the suggested folder's full path, for the
    // same purpose, and only while the folder looked at is refused.
    void theSuggestionIsLookedAtForTheSamePurpose()
    {
        using tavern::app::FolderState;
        FolderState state;
        QStringList asked;
        QList<FolderState::Purpose> purposes;
        FolderState::Actions actions;
        actions.check = [&](const QString &path, FolderState::Purpose purpose) {
            asked << path;
            purposes << purpose;
        };
        state.setActions(actions);
        FolderState::Check check;
        check.candidate = "~/gamez";
        check.candidatePath = "/home/user/gamez";
        check.finding = FolderState::Finding::NotEmpty;
        check.suggestion = "~/gamez/Tavern";
        check.suggestionPath = "/home/user/gamez/Tavern";
        check.kept = {"bliz"};
        state.setCheck(check, FolderState::Purpose::Move);
        QCOMPARE(state.suggestion(), QString("~/gamez/Tavern"));
        QCOMPARE(state.kept(), QStringList{"bliz"});
        state.useSuggestion();
        QCOMPARE(asked, QStringList{"/home/user/gamez/Tavern"});
        QCOMPARE(purposes, QList<FolderState::Purpose>{FolderState::Purpose::Move});
        // Looking at another folder forgets the suggestion and what stays.
        state.setChecking("~/x", "/home/user/x", FolderState::Purpose::Move);
        QVERIFY(state.suggestion().isEmpty());
        QVERIFY(state.kept().isEmpty());
        state.useSuggestion();
        QCOMPARE(asked.size(), 1);
        // A folder that may be used offers nothing.
        check.finding = FolderState::Finding::None;
        state.setCheck(check, FolderState::Purpose::Choose);
        state.useSuggestion();
        QCOMPARE(asked.size(), 1);
    }

    // Starting over while the folder is missing, with a folder its check
    // refuses: the same panel as the other pages, its suggestion as a
    // button that starts over there at once (the start over was confirmed
    // before the folder was chosen), and no second sentence above it.
    void aRefusedStartOverOffersTheFolderInside()
    {
        Fixture fixture;
        const QJsonObject refused{{"current", "/run/media/user/Games/Tavern"}, {"missing", true},
                                  {"missingDetail", "/run/media/user/Games/Tavern is not there"}, {"purpose", "Replace"},
                                  {"candidate", "~/Documents"}, {"candidatePath", "/home/user/Documents"}, {"finding", "Foreign"},
                                  {"suggestion", "~/Documents/Tavern"}, {"suggestionPath", "/home/user/Documents/Tavern"},
                                  {"failure", "foreign"}, {"failureDetail", "~/Documents already holds other files"}};
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "NotInstalled"}}}, {"folder", refused}}), QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QVERIFY(fixture.shown("startOverCheck"));
        QVERIFY(!fixture.shown("missingError"));
        QVERIFY(fixture.shown("startOverCheckUseSuggestion"));
        QCOMPARE(fixture.text("startOverCheckUseSuggestion"), fixture.tr("Use %1").arg("~/Documents/Tavern"));
        QVERIFY(fixture.shown("findFolderButton"));
        QVERIFY(fixture.shown("startOverButton"));
        QVERIFY(fixture.backend.calls().isEmpty());
        fixture.click("startOverCheckUseSuggestion");
        QCOMPARE(fixture.backend.calls(), QStringList{"replaceMissing"});
        // The panel goes with the request; the result comes from the backend.
        fixture.settle();
        QVERIFY(!fixture.shown("startOverCheck"));
        // No suggestion: the panel without the button.
        QJsonObject plain = refused;
        plain.remove("suggestion");
        plain.remove("suggestionPath");
        QCOMPARE(fixture.backend.apply({{"folder", plain}}), QString());
        fixture.settle();
        QVERIFY(fixture.shown("startOverCheck"));
        QVERIFY(!fixture.shown("startOverCheckUseSuggestion"));
        // A failure that is not a check's refusal stays a sentence.
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{{"current", "/run/media/user/Games/Tavern"}, {"missing", true},
                                                               {"failure", "io"}, {"failureDetail", "cannot create /x"}}}}),
                 QString());
        fixture.settle();
        QVERIFY(!fixture.shown("startOverCheck"));
        QVERIFY(fixture.shown("missingError"));
    }

    // Replace: the suggestion and the real place go straight to starting
    // over, not to another look.
    void aRefusedStartOverUsesTheSuggestionAtOnce()
    {
        using tavern::app::FolderState;
        FolderState state;
        QStringList checked, replaced;
        FolderState::Actions actions;
        actions.check = [&](const QString &path, FolderState::Purpose) { checked << path; };
        actions.replaceMissing = [&](const QString &path) { replaced << path; };
        state.setActions(actions);
        state.setMissing(true, "gone");
        FolderState::Check check;
        check.candidate = "~/Documents";
        check.candidatePath = "/home/user/Documents";
        check.finding = FolderState::Finding::Foreign;
        check.suggestion = "~/Documents/Tavern";
        check.suggestionPath = "/home/user/Documents/Tavern";
        state.setCheck(check, FolderState::Purpose::Replace);
        state.useSuggestion();
        QCOMPARE(replaced, QStringList{"/home/user/Documents/Tavern"});
        QVERIFY(checked.isEmpty());
        // The refusal shown before is gone with the new request.
        QCOMPARE(state.checkState(), FolderState::CheckState::Idle);
        QVERIFY(state.suggestion().isEmpty());
        check.finding = FolderState::Finding::ThroughLink;
        check.realPath = "/mnt/big/Documents";
        state.setCheck(check, FolderState::Purpose::Replace);
        state.useRealPath();
        QCOMPARE(replaced, (QStringList{"/home/user/Documents/Tavern", "/mnt/big/Documents"}));
        // Not while the folder is back.
        state.setMissing(false);
        state.setCheck(check, FolderState::Purpose::Replace);
        state.useSuggestion();
        QCOMPARE(replaced.size(), 2);
        QVERIFY(checked.isEmpty());
    }

    void aNewerTavernIsOfferedQuietly()
    {
        Fixture fixture;
        const QJsonObject ready{{"install", "Installed"}, {"login", "LoggedIn"}, {"installedVersion", "37.0.2.256589"},
                                {"availableVersion", "37.0.2.256589"}};
        QCOMPARE(fixture.backend.apply({{"set", ready}, {"tavernRelease", QJsonObject{{"newer", "0.10.0"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QVERIFY(fixture.shown("tavernReleaseNotice"));
        // The fake backend is a system package unless a test says otherwise:
        // the package manager installs the new one, the button opens the
        // release page.
        QCOMPARE(fixture.text("tavernReleaseText"), QString("Tavern 0.10.0 is out. Install the new package with your package manager."));
        QCOMPARE(fixture.text("tavernReleaseGetButton"), QString("Get Tavern 0.10.0"));
        QVERIFY(!fixture.shown("tavernUpdateButton"));
        // Play keeps its place and the focus; the notice sits below the
        // actions and above the version line.
        QVERIFY(fixture.item("primaryButton")->hasActiveFocus());
        QCOMPARE(fixture.text("primaryButton"), QString("Play"));
        const QRectF notice = sceneBox(fixture.item("tavernReleaseNotice"));
        QVERIFY(sceneBox(fixture.item("actions")).bottom() + 8 <= notice.top());
        QVERIFY(notice.bottom() <= sceneBox(fixture.item("versionLine")).top());
        QVERIFY(fixture.item("tavernReleaseNotice")->height() < fixture.item("primaryButton")->height());

        // The page opens in the browser, built under the project's address.
        fixture.click("tavernReleaseGetButton");
        QCOMPARE(fixture.backend.openedAddresses(),
                 QList<QUrl>{QUrl(tavern::releasecheck::builtInProject().page.toString() + "/releases/tag/v0.10.0")});
        QVERIFY(fixture.shown("tavernReleaseNotice"));
        // Not now hides it and is remembered for that version.
        fixture.click("tavernReleaseLaterButton");
        QTRY_VERIFY(!fixture.shown("tavernReleaseNotice"));
        QCOMPARE(fixture.backend.dismissedReleases(), QStringList{"0.10.0"});
        QTRY_VERIFY(fixture.item("primaryButton")->hasActiveFocus());
        // A newer one comes back.
        QCOMPARE(fixture.backend.apply({{"tavernRelease", QJsonObject{{"newer", "0.11.0"}}}}), QString());
        QTRY_VERIFY(fixture.shown("tavernReleaseNotice"));
        QCOMPARE(fixture.text("tavernReleaseGetButton"), QString("Get Tavern 0.11.0"));

        // The setting off: nothing is shown, and nothing opens.
        QVERIFY(fixture.settings().change(Settings::Field::TavernReleaseNotice, false).ok());
        QTRY_VERIFY(!fixture.shown("tavernReleaseNotice"));
        QCOMPARE(fixture.backend.newerTavernVersion(), QString());
        fixture.backend.openTavernRelease();
        QCOMPARE(fixture.backend.openedAddresses().size(), 1);
        QCOMPARE(fixture.backend.writtenSettings().last().tavernReleaseNotice, false);
        QVERIFY(fixture.settings().change(Settings::Field::TavernReleaseNotice, true).ok());
        QTRY_VERIFY(fixture.shown("tavernReleaseNotice"));

        // A Tavern that does not look (a build of the sources) never shows it.
        QCOMPARE(fixture.backend.apply({{"tavernRelease", QJsonObject{{"checks", false}, {"newer", "0.11.0"}}}}), QString());
        QTRY_VERIFY(!fixture.shown("tavernReleaseNotice"));
        QCOMPARE(fixture.backend.calls(), QStringList());
    }

    // The installed copy updates itself from the notice: offered, running
    // with its progress and Cancel, cancelled, failed on the checksum with
    // the details folded away, and done, which restarts Tavern. While it
    // runs the game waits, and while the game runs it waits.
    void tavernUpdatesItselfFromTheNotice()
    {
        Fixture fixture;
        const QJsonObject ready{{"install", "Installed"}, {"login", "LoggedIn"}, {"installedVersion", "37.0.2.256589"},
                                {"availableVersion", "37.0.2.256589"}};
        const QJsonObject installed{{"kind", "InstalledCopy"}, {"version", "0.1.2"}, {"runningPath", "~/.local/lib/tavern/Tavern.AppImage"}};
        QCOMPARE(fixture.backend.apply({{"set", ready}, {"thisTavern", installed}, {"tavernRelease", QJsonObject{{"newer", "0.1.3"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.settle();

        // Offered.
        QVERIFY(fixture.shown("tavernReleaseNotice"));
        QCOMPARE(fixture.text("tavernReleaseText"), QString("A new version of Tavern is out."));
        QVERIFY(fixture.shown("tavernUpdateButton"));
        QCOMPARE(fixture.text("tavernUpdateButton"), QString("Update Tavern to 0.1.3"));
        QVERIFY(!fixture.shown("tavernReleaseGetButton"));
        QVERIFY(fixture.item("primaryButton")->hasActiveFocus());
        // Reached by the keyboard like every button: focused and Space.
        QVERIFY(fixture.item("tavernUpdateButton")->property("activeFocusOnTab").toBool());
        fixture.item("tavernUpdateButton")->forceActiveFocus(Qt::TabFocusReason);
        fixture.key(Qt::Key_Space);
        QTRY_COMPARE(fixture.backend.calls(), QStringList{"tavernUpdate"});

        // Running: how much, how fast, and Cancel; the game waits.
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"step", "Downloading"}, {"bytesDone", 52300000}, {"bytesTotal", 158620152},
                                                                     {"bytesPerSecond", 8100000}}}}),
                 QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"), QString("Downloading Tavern 0.1.3: 52.3 MB of 158.6 MB, 8.1 MB/s"));
        QVERIFY(fixture.shown("tavernUpdateCancelButton"));
        QVERIFY(!fixture.shown("tavernUpdateButton"));
        QVERIFY(!fixture.shown("tavernReleaseLaterButton"));
        QVERIFY(!fixture.backend.allows(Backend::Action::Play));
        QVERIFY(!fixture.backend.allows(Backend::Action::Verify));
        QCOMPARE(fixture.text("primaryButton"), QString("Please wait…"));
        QVERIFY(!fixture.item("primaryButton")->isEnabled());
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"step", "Verifying"}}}}), QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"), QString("Checking the download…"));
        // Once the new Tavern installs itself there is nothing to cancel.
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"step", "Installing"}}}}), QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"), QString("Installing Tavern 0.1.3…"));
        QVERIFY(!fixture.shown("tavernUpdateCancelButton"));
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"step", "Downloading"}}}}), QString());

        // Cancelled: said plainly, and offered again.
        fixture.click("tavernUpdateCancelButton");
        QCOMPARE(fixture.backend.calls(), (QStringList{"tavernUpdate", "cancelTavernUpdate"}));
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"finish", "Cancelled"}}}}), QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"), QString("The update was stopped. This version keeps working."));
        QVERIFY(fixture.shown("tavernUpdateButton"));
        QVERIFY(fixture.backend.allows(Backend::Action::Play));
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));

        // Failed on the checksum: one sentence, the details folded away.
        fixture.click("tavernUpdateButton");
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"finish", "Failed"}, {"kind", "checksum"},
                                                                     {"detail", "Tavern-0.1.3-x86_64.AppImage has SHA-256 4c1e, SHA256SUMS says 77b0"}}}}),
                 QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"),
                     QString("The download did not match the release, so it was deleted. This version keeps working."));
        QVERIFY(!fixture.shown("tavernUpdateDetails"));
        QVERIFY(fixture.shown("tavernUpdateRetryButton"));
        fixture.click("tavernUpdateDetailsButton");
        QTRY_VERIFY(fixture.shown("tavernUpdateDetails"));
        QVERIFY(fixture.text("tavernUpdateDetails").contains("SHA256SUMS says 77b0"));
        QCOMPARE(fixture.text("tavernUpdateDetailsButton"), QString("Hide details"));

        // Done: it restarts by itself into the new version.
        fixture.click("tavernUpdateRetryButton");
        QCOMPARE(fixture.backend.calls().count("tavernUpdate"), 3);
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"finish", "Done"}}}}), QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"), QString("Tavern 0.1.3 is installed. Restarting…"));
        QCOMPARE(fixture.backend.calls().last(), QString("restartTavern"));
        QVERIFY(!fixture.shown("tavernUpdateButton"));
        QVERIFY(!fixture.shown("tavernReleaseLaterButton"));
        QVERIFY(!fixture.backend.allows(Backend::Action::Play));
    }

    // While the game runs (or is installed or checked) the button waits,
    // and says why in one sentence.
    void tavernUpdateWaitsForTheGame()
    {
        Fixture fixture;
        const QJsonObject running{{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Running"}, {"installedVersion", "37.0.2.256589"},
                                  {"availableVersion", "37.0.2.256589"}};
        QCOMPARE(fixture.backend.apply({{"set", running},
                                        {"thisTavern", QJsonObject{{"kind", "InstalledCopy"}, {"runningPath", "~/.local/lib/tavern/Tavern.AppImage"}}},
                                        {"tavernRelease", QJsonObject{{"newer", "0.1.3"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QCOMPARE(fixture.text("tavernReleaseText"), QString("Tavern can update itself once the game is closed."));
        QVERIFY(fixture.shown("tavernUpdateButton"));
        QVERIFY(!fixture.item("tavernUpdateButton")->isEnabled());
        fixture.backend.tavernUpdate()->start();
        QCOMPARE(fixture.backend.calls(), QStringList());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"game", "Stopped"}, {"install", "Verifying"}}}}), QString());
        QTRY_COMPARE(fixture.text("tavernReleaseText"), QString("Tavern can update itself once the game's download or check has finished."));
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}}}}), QString());
        QTRY_VERIFY(fixture.item("tavernUpdateButton")->isEnabled());
        QCOMPARE(fixture.text("tavernReleaseText"), QString("A new version of Tavern is out."));
    }

    // A file run without installing: the sentence says where the new one
    // goes; and Settings > About has the same button and progress.
    void tavernUpdateBesideAndInTheSettings()
    {
        Fixture fixture;
        const QJsonObject ready{{"install", "Installed"}, {"login", "LoggedIn"}, {"installedVersion", "37.0.2.256589"},
                                {"availableVersion", "37.0.2.256589"}};
        QCOMPARE(fixture.backend.apply({{"set", ready},
                                        {"thisTavern", QJsonObject{{"kind", "File"}, {"runningPath", "~/Downloads/Tavern-0.1.2-x86_64.AppImage"}}},
                                        {"tavernRelease", QJsonObject{{"newer", "0.1.3"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QCOMPARE(fixture.text("tavernReleaseText"),
                 QString("Tavern 0.1.3 is out. Updating saves it next to this file, in ~/Downloads, and opens it from there; this file stays."));
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        fixture.settle();
        reveal(fixture, "tavernUpdateRow");
        QVERIFY(fixture.shown("tavernUpdateRow"));
        QCOMPARE(fixture.text("tavernUpdateSettingsButton"), QString("Update Tavern to 0.1.3"));
        fixture.click("tavernUpdateSettingsButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"tavernUpdate"});
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"step", "Downloading"}, {"bytesDone", 1000000}, {"bytesTotal", 158620152}}}}),
                 QString());
        QTRY_VERIFY(fixture.shown("tavernUpdateBar"));
        QVERIFY(fixture.shown("tavernUpdateSettingsCancel"));
        QCOMPARE(fixture.item("tavernUpdateRow")->property("description").toString(), QString("Downloading Tavern 0.1.3: 1.0 MB of 158.6 MB"));
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"finish", "Failed"}, {"kind", "network"}, {"detail", "connection reset"}}}}),
                 QString());
        QTRY_VERIFY(fixture.shown("tavernUpdateError"));
        QCOMPARE(fixture.text("tavernUpdateErrorTitle"), QString("Tavern could not download the new version. This version keeps working."));
        QCOMPARE(fixture.backend.apply({{"tavernUpdate", QJsonObject{{"stage", "Done"}, {"step", "Restarting"}}}}), QString());
        QTRY_COMPARE(fixture.item("tavernUpdateRow")->property("description").toString(),
                     QString("Tavern 0.1.3 is saved next to this file. Opening it…"));
    }

    // A system package: the release page and one sentence, in the notice
    // and in Settings; a build of the sources: no button.
    void tavernUpdateForAPackageOrASourceBuild()
    {
        Fixture fixture;
        const QJsonObject ready{{"install", "Installed"}, {"login", "LoggedIn"}, {"installedVersion", "37.0.2.256589"},
                                {"availableVersion", "37.0.2.256589"}};
        QCOMPARE(fixture.backend.apply({{"set", ready}, {"thisTavern", QJsonObject{{"kind", "Package"}}},
                                        {"tavernRelease", QJsonObject{{"newer", "0.1.3"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QCOMPARE(fixture.text("tavernReleaseText"), QString("Tavern 0.1.3 is out. Install the new package with your package manager."));
        QVERIFY(!fixture.shown("tavernUpdateButton"));
        fixture.click("tavernReleaseGetButton");
        QCOMPARE(fixture.backend.openedAddresses(),
                 QList<QUrl>{QUrl(tavern::releasecheck::builtInProject().page.toString() + "/releases/tag/v0.1.3")});
        fixture.backend.tavernUpdate()->start();
        QCOMPARE(fixture.backend.calls(), QStringList());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        fixture.settle();
        reveal(fixture, "tavernUpdateRow");
        QVERIFY(fixture.shown("tavernReleaseSettingsGetButton"));
        QVERIFY(!fixture.shown("tavernUpdateSettingsButton"));
        QCOMPARE(fixture.backend.apply({{"thisTavern", QJsonObject{{"kind", "Source"}}}}), QString());
        QTRY_VERIFY(!fixture.shown("tavernUpdateRow"));
    }

    // "Check for Tavern updates" in Settings > About, with the daily check
    // switched off: the button waits while the check runs (a second press
    // asks nothing), then one sentence says what was found; a newer
    // version brings the same row and notice as the daily check, a
    // package's button opens the release page, and the switch stays off.
    void checkingForTavernUpdatesByHand()
    {
        Fixture fixture;
        const QJsonObject ready{{"install", "Installed"}, {"login", "LoggedIn"}, {"installedVersion", "37.0.2.256589"},
                                {"availableVersion", "37.0.2.256589"}};
        QCOMPARE(fixture.backend.load(QJsonObject{
                     {"checkTavern", QJsonArray{QJsonObject{{"tavernCheck", QJsonObject{{"state", "Asking"}}}},
                                                QJsonObject{{"after", 400},
                                                            {"tavernRelease", QJsonObject{{"newer", "0.2.0"}}},
                                                            {"tavernCheck", QJsonObject{{"state", "Newer"}, {"version", "0.2.0"}}}}}}}),
                 QString());
        QCOMPARE(fixture.backend.apply({{"set", ready},
                                        {"tavernRelease", QJsonObject{{"checks", true}}},
                                        {"settings", QJsonObject{{"values", QJsonObject{{"tavernReleaseNotice", false}}}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "tavernCheckButton");
        QVERIFY(fixture.shown("tavernCheckRow"));
        QCOMPARE(fixture.item("tavernCheckRow")->property("label").toString(), QString("Is there a new version?"));
        QCOMPARE(fixture.item("tavernCheckRow")->property("description").toString(),
                 QString("Tavern asks GitHub right away, also when the daily check is off."));
        QCOMPARE(fixture.text("tavernCheckButton"), QString("Check for Tavern updates"));
        QVERIFY(fixture.item("tavernCheckButton")->isEnabled());
        QVERIFY(!fixture.shown("tavernUpdateRow"));

        // Reached by the keyboard like every button: focused and Space.
        QVERIFY(fixture.item("tavernCheckButton")->property("activeFocusOnTab").toBool());
        fixture.item("tavernCheckButton")->forceActiveFocus(Qt::TabFocusReason);
        fixture.key(Qt::Key_Space);
        QTRY_COMPARE(fixture.backend.calls(), QStringList{"checkTavern"});
        QTRY_COMPARE(fixture.text("tavernCheckButton"), QString("Checking…"));
        QVERIFY(!fixture.item("tavernCheckButton")->isEnabled());
        QCOMPARE(fixture.item("tavernCheckRow")->property("label").toString(), QString("Looking for a new version…"));
        QCOMPARE(fixture.item("tavernCheckRow")->property("description").toString(), QString());
        // While it runs, more presses ask nothing.
        fixture.backend.checkTavernNow();
        fixture.click("tavernCheckButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"checkTavern"});

        // A newer version: said with its number, and the row below offers
        // it as the daily check's find would, with the switch still off.
        QTRY_COMPARE(fixture.item("tavernCheckRow")->property("label").toString(), QString("A new version is out: Tavern 0.2.0."));
        QVERIFY(fixture.item("tavernCheckButton")->isEnabled());
        QCOMPARE(fixture.text("tavernCheckButton"), QString("Check for Tavern updates"));
        QCOMPARE(fixture.backend.newerTavernVersion(), QString("0.2.0"));
        QVERIFY(!fixture.settings().tavernReleaseNotice());
        QVERIFY(fixture.backend.writtenSettings().isEmpty());
        // The row has only just appeared: let the page lay it out before
        // scrolling to its button, or the press lands where it was not yet.
        QTRY_VERIFY(fixture.shown("tavernUpdateRow"));
        fixture.settle();
        reveal(fixture, "tavernReleaseSettingsGetButton");
        QCOMPARE(fixture.text("tavernReleaseSettingsGetButton"), QString("Get Tavern 0.2.0"));
        // Nothing is fetched until that button is pressed; a package's
        // opens the release page.
        QVERIFY(fixture.backend.openedAddresses().isEmpty());
        fixture.click("tavernReleaseSettingsGetButton");
        QTRY_COMPARE(fixture.backend.openedAddresses(),
                 QList<QUrl>{QUrl(tavern::releasecheck::builtInProject().page.toString() + "/releases/tag/v0.2.0")});
        QCOMPARE(fixture.backend.calls(), QStringList{"checkTavern"});

        // The other answers, in one sentence each.
        QCOMPARE(fixture.backend.apply({{"tavernCheck", QJsonObject{{"state", "Newest"}}}, {"tavernRelease", QJsonObject{{"newer", ""}}}}),
                 QString());
        QTRY_COMPARE(fixture.item("tavernCheckRow")->property("label").toString(), QString("You have the newest Tavern."));
        QTRY_VERIFY(!fixture.shown("tavernUpdateRow"));
        QCOMPARE(fixture.backend.apply({{"tavernCheck", QJsonObject{{"state", "Failed"}}}}), QString());
        QTRY_COMPARE(fixture.item("tavernCheckRow")->property("label").toString(),
                     QString("Tavern could not check for a new version. Try again later."));
        QVERIFY(fixture.item("tavernCheckButton")->isEnabled());

        // A Tavern built from the sources does not look: no button.
        QCOMPARE(fixture.backend.apply({{"tavernRelease", QJsonObject{{"checks", false}}}}), QString());
        QTRY_VERIFY(!fixture.shown("tavernCheckRow"));
        fixture.backend.checkTavernNow();
        QCOMPARE(fixture.backend.calls(), QStringList{"checkTavern"});
    }

    void theClosedShopIsSaidOnceInTheSettings()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        fixture.settle();
        // The settings row's button is not on the main page; the main page
        // has its own quiet one in the header.
        QVERIFY(!fixture.shown("openShopButton"));
        QVERIFY(fixture.shown("shopButton"));
        fixture.click("settingsButton");
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "openShopButton");
        QVERIFY(fixture.shown("shopRow"));
        QCOMPARE(fixture.item("shopRow")->property("description").toString(),
                 QString("The in-game shop is closed in Tavern, also for gold. "
                         "What you buy in the Battle.net shop shows up in the game."));
        QCOMPARE(fixture.text("openShopButton"), QString("Open the Battle.net shop"));

        // The button hands Blizzard's public shop page to the browser; the
        // fake backend only records it.
        QVERIFY(fixture.backend.openedAddresses().isEmpty());
        fixture.click("openShopButton");
        QCOMPARE(fixture.backend.openedAddresses(), QList<QUrl>{QUrl("https://shop.battle.net/family/hearthstone")});
        const QUrl shop = Backend::shopPage();
        QCOMPARE(shop.scheme(), QString("https"));
        QVERIFY(shop.host() == "battle.net" || shop.host().endsWith(".battle.net"));
        QVERIFY(shop.userInfo().isEmpty() && shop.query().isEmpty());
        // Nothing else was asked of the backend, and nothing was written.
        QCOMPARE(fixture.backend.calls(), QStringList());
        QVERIFY(fixture.backend.writtenSettings().isEmpty());
    }

    // The shop one click from the main page, in every state that has the
    // settings button too, beside it in the header and not in the row of
    // the main action; by pointer and by keyboard alike.
    void theShopIsOneClickFromTheMainPage()
    {
        Fixture fixture;
        QVERIFY(fixture.load());
        fixture.settle();
        const QList<QJsonObject> states{
            {{"set", QJsonObject{{"install", "Unknown"}, {"login", "LoggedOut"}, {"game", "Stopped"}}}},
            {{"set", QJsonObject{{"install", "NotInstalled"}}}},
            {{"set", QJsonObject{{"install", "Installing"}, {"bytesDone", 1000}, {"bytesTotal", 9000}}}},
            {{"set", QJsonObject{{"install", "Verifying"}}}},
            {{"set", QJsonObject{{"install", "UpdateAvailable"}, {"login", "LoggedIn"}}}},
            {{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}, {"game", "Running"}}}},
            {{"set", QJsonObject{{"install", "Installed"}, {"game", "Stopped"}}}, {"error", QJsonObject{{"kind", "Network"}, {"message", "offline"}}}},
            {{"folder", QJsonObject{{"current", "/run/media/user/Games/Tavern"}, {"missing", true}, {"missingDetail", "not there"}}}},
        };
        QQuickItem *shop = fixture.item("shopButton");
        QVERIFY(shop);
        for (const QJsonObject &state : states) {
            const QString name = QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact));
            QCOMPARE(fixture.backend.apply(state), QString());
            fixture.settle();
            QVERIFY2(fixture.shown("settingsButton"), qPrintable(name));
            QVERIFY2(fixture.shown("shopButton"), qPrintable(name));
            QVERIFY2(shop->isEnabled(), qPrintable(name));
            // Beside the settings, above the main action's row.
            QCOMPARE(shop->parentItem(), fixture.item("settingsButton")->parentItem());
            QVERIFY2(!fixture.item("actions")->isAncestorOf(shop), qPrintable(name));
        }
        QCOMPARE(fixture.text("shopButton"), QString("Shop"));
        QCOMPARE(shop->property("iconName").toString(), QString("external"));
        QCOMPARE(shop->property("toolTipText").toString(),
                 QString("Opens the Battle.net shop in your browser. The in-game shop is closed in Tavern."));
        QVERIFY(fixture.backend.openedAddresses().isEmpty());
        fixture.click("shopButton");
        QCOMPARE(fixture.backend.openedAddresses(), QList<QUrl>{Backend::shopPage()});
        QCOMPARE(Backend::shopPage(), QUrl("https://shop.battle.net/family/hearthstone"));
        // Reached with Tab, pressed with Space; its sentence shows on focus.
        QVERIFY(shop->activeFocusOnTab());
        shop->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(shop->hasActiveFocus());
        fixture.key(Qt::Key_Space);
        QTRY_COMPARE(fixture.backend.openedAddresses().size(), 2);
        QCOMPARE(fixture.backend.openedAddresses().last(), Backend::shopPage());
        // It asks nothing else of the backend.
        QVERIFY(fixture.backend.writtenSettings().isEmpty());
    }

    void theShopButtonSpeaksPolish()
    {
        Fixture fixture("pl");
        QVERIFY(fixture.load());
        fixture.settle();
        // Translated, both the word and the sentence.
        QCOMPARE(fixture.text("shopButton"), fixture.tr("Shop"));
        QVERIFY(fixture.tr("Shop") != QString("Shop"));
        const char *sentence = "Opens the Battle.net shop in your browser. The in-game shop is closed in Tavern.";
        QCOMPARE(fixture.item("shopButton")->property("toolTipText").toString(), fixture.tr(sentence));
        QVERIFY(fixture.tr(sentence) != QString(sentence));
    }

    // The game refused the saved login: one plain sentence, "Log in
    // again" as the main action and "Play anyway" beside it, by mouse and
    // by keyboard; a new login takes it away.
    void aRefusedLoginOffersToLogInAgainOrPlay()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}, {"loginRefused", true}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QCOMPARE(fixture.text("headline"), QString("Log in again to play"));
        QCOMPARE(fixture.text("detail"), QString("Battle.net did not accept your saved login the last time the game started."));
        QCOMPARE(fixture.text("primaryButton"), QString("Log in again"));
        QVERIFY(fixture.shown("playButton"));
        QCOMPARE(fixture.text("playButton"), QString("Play anyway"));
        QCOMPARE(accessibleName(fixture.item("playButton")), QString("Play anyway"));
        QCOMPARE(fixture.text("loginStatus"), QString("Login not accepted"));
        // Log out stays where it was.
        QVERIFY(fixture.shown("logOutButton"));
        fixture.click("playButton");
        QCOMPARE(fixture.backend.calls(), QStringList{"play"});
        fixture.click("primaryButton");
        QCOMPARE(fixture.backend.calls(), (QStringList{"play", "logIn"}));
        // The keys: P plays, L logs in.
        fixture.key(Qt::Key_P);
        fixture.key(Qt::Key_L);
        QCOMPARE(fixture.backend.calls(), (QStringList{"play", "logIn", "play", "logIn"}));
        // In Polish too.
        const QJsonObject polish = QJsonDocument::fromJson(readFile(":/tavern/app/i18n/pl.json")).object();
        for (const char *english : {"Log in again", "Play anyway", "Log in again to play", "Login not accepted",
                                    "Battle.net did not accept your saved login the last time the game started."})
            QVERIFY2(!polish.value(QLatin1StringView(english)).toString().isEmpty(), english);

        // Logged in anew: the usual page.
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"loginRefused", false}}}}), QString());
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Play"));
        QVERIFY(!fixture.shown("playButton"));
        QCOMPARE(fixture.text("headline"), QString("Ready to play"));
        QCOMPARE(fixture.text("loginStatus"), QString("Logged in"));
        // Logged out: nothing about a refused login is left.
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"login", "LoggedOut"}, {"loginRefused", true}}}}), QString());
        QTRY_COMPARE(fixture.text("primaryButton"), QString("Log in"));
        QVERIFY(!fixture.shown("playButton"));
    }

    // Settings, Game logs: the switch, the game's own setup, the folder.
    void theGameLogsSectionSwitchesAndOpens()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}},
                                        {"gameLogs", QJsonObject{{"netLog", "Off"}, {"folder", "~/Games/Tavern/game-home/.local/state/tavern"}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "netLogSwitch");
        QQuickItem *toggle = fixture.item("netLogSwitch");
        QCOMPARE(toggle->property("checked").toBool(), false);
        QVERIFY(toggle->isEnabled());
        QCOMPARE(accessibleName(toggle), QString("Detailed network log"));
        fixture.click("netLogSwitch");
        QCOMPARE(fixture.backend.calls(), QStringList{"netLogOn"});
        QTRY_COMPARE(toggle->property("checked").toBool(), true);
        QCOMPARE(fixture.backend.netLog(), Backend::NetLog::On);
        // By keyboard: Space on the focused switch.
        toggle->forceActiveFocus(Qt::TabFocusReason);
        fixture.key(Qt::Key_Space);
        QTRY_COMPARE(fixture.backend.calls(), (QStringList{"netLogOn", "netLogOff"}));
        QTRY_COMPARE(toggle->property("checked").toBool(), false);
        // Nothing went into the settings file: the state is the game's file.
        QVERIFY(fixture.backend.writtenSettings().isEmpty());

        reveal(fixture, "openLogsButton");
        QCOMPARE(fixture.text("logsFolder"), QString("~/Games/Tavern/game-home/.local/state/tavern"));
        fixture.click("openLogsButton");
        QCOMPARE(fixture.backend.calls().last(), QString("openLogs"));

        // The game's own setup: said, and the switch cannot change it.
        QCOMPARE(fixture.backend.apply({{"gameLogs", QJsonObject{{"netLog", "Foreign"}, {"folder", "~/Games/Tavern/game-home/.local/state/tavern"}}}}),
                 QString());
        fixture.settle();
        QVERIFY(!toggle->isEnabled());
        QCOMPARE(toggle->property("checked").toBool(), false);
        QString description;
        for (QQuickItem *row = toggle; row && description.isEmpty(); row = row->parentItem())
            description = row->property("description").toString();
        QCOMPARE(description, QString("The game already has its own logging setup, so Tavern leaves it as it is."));
        const qsizetype before = fixture.backend.calls().size();
        fixture.backend.setNetLog(true);
        QCOMPARE(fixture.backend.calls().size(), before);
        // Not known yet (no folder): no switch, no folder to open.
        QCOMPARE(fixture.backend.apply({{"gameLogs", QJsonObject()}}), QString());
        fixture.settle();
        QVERIFY(!toggle->isEnabled());
        QVERIFY(!fixture.item("openLogsButton")->isEnabled());
        QCOMPARE(fixture.text("logsFolder"), QString("Not known yet"));
    }

    void theSettingSaysWhatIsAsked()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"tavernRelease", QJsonObject{{"checks", true}}}}), QString());
        QVERIFY(fixture.load());
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "tavernReleaseSwitch");
        QVERIFY(fixture.shown("tavernReleaseRow"));
        QVERIFY(!fixture.shown("tavernReleasePackageRow"));
        QCOMPARE(fixture.item("tavernReleaseRow")->property("label").toString(), QString("Tell me when a new version of Tavern is out"));
        QVERIFY(fixture.item("tavernReleaseRow")->property("description").toString().contains("GitHub"));
        QCOMPARE(fixture.item("tavernReleaseSwitch")->property("checked").toBool(), true);
        fixture.click("tavernReleaseSwitch");
        QTRY_COMPARE(fixture.settings().tavernReleaseNotice(), false);
        QCOMPARE(fixture.item("tavernReleaseSwitch")->property("checked").toBool(), false);
        // The value reaches the settings file's writer.
        QCOMPARE(fixture.backend.writtenSettings().size(), 1);
        QCOMPARE(fixture.backend.writtenSettings().last().tavernReleaseNotice, false);

        // An installed package: no switch, one sentence instead.
        QCOMPARE(fixture.backend.apply({{"tavernRelease", QJsonObject{{"checks", false}}}}), QString());
        QTRY_VERIFY(!fixture.shown("tavernReleaseRow"));
        QVERIFY(fixture.shown("tavernReleasePackageRow"));
        QVERIFY(fixture.item("tavernReleasePackageRow")->property("description").toString().contains("source code"));
    }

    void theReleaseSettingIsKeptInTheFile()
    {
        SettingsValues values;
        values.tavernReleaseNotice = false;
        const QJsonObject written = tavern::app::settingsObject(values, {});
        QCOMPARE(written.value("tavernReleaseNotice").toBool(true), false);
        QTemporaryDir dir;
        const QString path = dir.filePath("settings.json");
        writeFile(path, QJsonDocument(written).toJson());
        const tavern::app::SettingsFile read = tavern::app::readSettingsFile(path, FakeBackend::gameLocales());
        QVERIFY2(read.unreadable.isEmpty(), qPrintable(read.unreadable));
        QCOMPARE(read.values.tavernReleaseNotice, false);
        // Missing: on, the default.
        writeFile(path, R"({"format": 1})");
        QCOMPARE(tavern::app::readSettingsFile(path, FakeBackend::gameLocales()).values.tavernReleaseNotice, true);
        writeFile(path, R"({"format": 1, "tavernReleaseNotice": "yes"})");
        QVERIFY(!tavern::app::readSettingsFile(path, FakeBackend::gameLocales()).unreadable.isEmpty());
    }

    void closeOnLaunchQuitsWhenTheGameIsUp()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.loadFile(sourceRoot + "/tests/app/scripts/flow.json"), QString());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}},
                                        {"settings", QJsonObject{{"values", QJsonObject{{"closeOnLaunch", true}}}}}}),
                 QString());
        QVERIFY(fixture.load());
        QSignalSpy quit(fixture.engine.get(), &QQmlEngine::quit);
        fixture.key(Qt::Key_P);
        QTRY_COMPARE(fixture.backend.gameState(), Backend::GameState::Running);
        QTRY_COMPARE(quit.count(), 1);
        // No question: the game is meant to outlive the window here.
        QVERIFY(!fixture.popupOpen("quitDialog"));
    }

    void thePictureFollowsTheStateAndIsSharp()
    {
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QVERIFY(fixture.load());
        QQuickItem *image = fixture.item("illustrationImage");
        // The full-size file, drawn at half its pixels at the default size:
        // one image pixel per device pixel at scale 2.
        QCOMPARE(image->property("sourceSize").toSize(), QSize(1600, 900));
        QCOMPARE(image->size(), QSizeF(800, 450));
        QCOMPARE(image->opacity(), 1.0);
        QVERIFY(fixture.item("firelight")->isVisible());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"game", "Running"}}}}), QString());
        // Dimmed while the game runs, and the fire rests.
        QTRY_VERIFY(image->opacity() < 0.5);
        QVERIFY(!fixture.item("firelight")->isVisible());
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"game", "Stopped"}}},
                                        {"settings", QJsonObject{{"values", QJsonObject{{"firelight", false}}}}}}),
                 QString());
        QTRY_COMPARE(image->opacity(), 1.0);
        QVERIFY(!fixture.item("firelight")->isVisible());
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
        QCOMPARE(fixture.text("progressPercent"), QString("40%"));
        QCOMPARE(fixture.text("progressFirstLine"), QString("2.1 GB of 5.3 GB · 18.4 MB/s"));
        QCOMPARE(fixture.text("progressSecondLine"), QString("4,812 of 12,034 files"));
        // 3.18 GB left at 18.4 MB/s is 173 s, shown as whole minutes.
        QCOMPARE(fixture.text("progressTimeLeft"), QString("About 3 min left"));

        QVERIFY(QFile::remove(fixture.dir.path() + "/language"));
        QVERIFY(writeFile(fixture.dir.path() + "/language", "pl\n"));
        QTRY_COMPARE(fixture.translator->language(), QString("pl"));
        QTRY_COMPARE(fixture.text("primaryButton"), fixture.tr("Cancel"));
        QVERIFY(fixture.text("primaryButton") != "Cancel");
        // Sizes and counts take the Polish separators.
        QCOMPARE(fixture.text("progressFirstLine"),
                 fixture.tr("%1 · %2/s").arg(fixture.tr("%1 of %2").arg("2,1 GB", "5,3 GB"), "18,4 MB"));
        QVERIFY(fixture.text("progressSecondLine").contains(QString("12\u00a0034")));

        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"}}}}), QString());
        QQuickItem *fill = fixture.item("primaryFill");
        QVERIFY(fill);
        QTRY_COMPARE(fill->property("color").value<QColor>(), QColor("#FFD60A"));
        QVERIFY(writeFile(fixture.dir.path() + "/current/theme/colors.toml", "accent = \"#c6d0f5\"\n"));
        QTRY_COMPARE(fill->property("color").value<QColor>(), QColor("#c6d0f5"));
    }

    void rightToLeftMirrorsTheWindow()
    {
        Fixture fixture("ar");
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"},
                                                             {"installedVersion", "37.0.2.256589"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(QGuiApplication::layoutDirection(), Qt::RightToLeft);
        const qreal middle = fixture.window->width() / 2;
        // The buttons of the top bar at the left, the words and the main
        // button at the right, the picture on the left.
        QTRY_VERIFY(sceneBox(fixture.item("settingsButton")).right() < middle);
        QVERIFY(sceneBox(fixture.item("primaryButton")).left() > middle);
        QQuickItem *headline = fixture.item("headline");
        QVERIFY(visibleBox(headline, headline->boundingRect()).left() > middle);
        QVERIFY(sceneBox(fixture.item("illustration")).center().x() < middle);
        fixture.settle();
        saveShot(fixture, "ar-default-ready");
    }

    // ---- Every state in two languages and two accents: nothing is cut
    // short, every text reads on what is behind it, every allowed action has
    // its button, and the images are saved for the report when
    // TAVERN_APP_SCREENSHOTS names a directory.

    void layoutOfEveryState_data()
    {
        QTest::addColumn<QString>("language");
        QTest::addColumn<QString>("accent");
        QTest::addColumn<QString>("tag");
        QTest::addColumn<bool>("smallest");
        QTest::addColumn<bool>("save");
        QTest::newRow("en default") << "en" << QString() << "en-default" << false << true;
        QTest::newRow("en light") << "en" << "#c6d0f5" << "en-light" << false << true;
        QTest::newRow("pl default") << "pl" << QString() << "pl-default" << false << true;
        QTest::newRow("pl light") << "pl" << "#c6d0f5" << "pl-light" << false << true;
        // Checked, not saved: the longest language at the smallest size the
        // window allows.
        // A dark accent, saved too: the window's ground is always
        // dark, so the accent is what the desktop's theme changes, from the
        // light one above to this one.
        QTest::newRow("en dark") << "en" << "#7a1020" << "en-dark" << false << true;
        QTest::newRow("pl dark") << "pl" << "#7a1020" << "pl-dark" << false << true;
        QTest::newRow("pl smallest") << "pl" << QString() << "pl-smallest" << true
                                     << qEnvironmentVariableIsSet("TAVERN_APP_SMALLEST_SHOTS");
        // The same in the other of the two common default fonts: a system
        // shows the window in Liberation Sans or in the wider DejaVu Sans
        // (Debian's, Ubuntu's, and Arch's when both are installed, as in the
        // check workflow), and the narrowest window must hold either.
        QTest::newRow("pl smallest, other font") << "pl" << QString() << "pl-smallest-other-font" << true
                                                 << qEnvironmentVariableIsSet("TAVERN_APP_SMALLEST_SHOTS");
    }

    void layoutOfEveryState()
    {
        QFETCH(QString, language);
        QFETCH(QString, accent);
        QFETCH(QString, tag);
        QFETCH(bool, smallest);
        QFETCH(bool, save);
        const QJsonArray states = readJson(sourceRoot + "/tests/app/states.json").value("states").toArray();
        QCOMPARE(states.size(), 103);

        Fixture fixture(language, accent);
        QVERIFY(fixture.load());
        // The window's font reaches every control and popup in it (the
        // application's font does not reach the controls' style).
        QFont font = fixture.window->property("font").value<QFont>();
        const QString shown = QFontInfo(font).family();
        if (tag.endsWith("-other-font")) {
            const QString other = shown == QLatin1String("DejaVu Sans") ? QStringLiteral("Liberation Sans") : QStringLiteral("DejaVu Sans");
            if (!QFontDatabase::hasFamily(other))
                QSKIP(qPrintable(QStringLiteral("%1 is not installed here (the window shows %2)").arg(other, shown)));
            font.setFamilies({other});
            fixture.window->setProperty("font", font);
            QCOMPARE(QFontInfo(fixture.window->property("font").value<QFont>()).family(), other);
        }
        qInfo().noquote() << "font:" << QFontInfo(fixture.window->property("font").value<QFont>()).family();
        QCOMPARE(fixture.theme->accent(), accent.isEmpty() ? QString("#FFD60A") : accent);
        if (smallest) {
            fixture.window->resize(fixture.window->minimumSize());
            QTRY_COMPARE(fixture.window->size(), QSize(760, 600));
        } else {
            QCOMPARE(fixture.window->size(), QSize(960, 600));
        }

        for (const QJsonValue value : states) {
            const QJsonObject state = value.toObject();
            const QString name = state.value("name").toString();
            const QString where = tag + "-" + name;

            // Each state starts from the defaults, on the main page, with
            // nothing hovered.
            parkPointer(fixture.window);
            fixture.backend.dismissError();
            fixture.settings().load({}, FakeBackend::gameLocales());
            QCOMPARE(fixture.backend.apply({{"settings", QJsonObject{{"failWrites", ""}}}}), QString());
            QJsonObject set = state.value("set").toObject();
            for (const char *key : {"bytesDone", "bytesTotal", "filesDone", "filesTotal", "bytesPerSecond"})
                if (!set.contains(key))
                    set.insert(key, 0);
            if (!set.contains("progressStage"))
                set.insert("progressStage", "Transfer");
            if (!set.contains("loginRefused"))
                set.insert("loginRefused", false);
            // The folder's whole state every time: a chosen folder unless the
            // state says otherwise.
            // And no newer Tavern, in a Tavern that looks for one, unless
            // the state says otherwise.
            // Tavern's own update idle, and no check by hand asked, unless
            // the state says otherwise.
            QJsonObject update = state.value("tavernUpdate").toObject();
            if (!update.contains("stage"))
                update.insert("stage", "Idle");
            QJsonObject step{{"set", set}, {"folder", state.value("folder").toObject()},
                             {"tavernRelease", state.value("tavernRelease").toObject()},
                             {"thisTavern", state.value("thisTavern").toObject()},
                             {"tavernUpdate", update},
                             {"tavernCheck", state.value("tavernCheck").toObject()},
                             {"gameLogs", state.value("gameLogs").toObject()}};
            if (state.contains("error"))
                step.insert("error", state.value("error"));
            if (state.contains("settings"))
                step.insert("settings", state.value("settings"));
            QCOMPARE(fixture.backend.apply(step), QString());

            const bool settingsPage = state.value("page").toString() == "settings";
            if (settingsPage) {
                fixture.key(Qt::Key_Comma, Qt::ControlModifier);
                QTRY_VERIFY(fixture.shown("settingsPage"));
            }
            // The login page on the fake site: "slow" keeps
            // loading, "styled" is a page shaped like Battle.net's,
            // "linking" ends at the account site's dead end, "drop" fails
            // to load, "browser" hands the login to the system browser.
            const QString login = state.value("login").toString();
            if (!login.isEmpty()) {
                attachLogin(fixture);
                loginSite().site.setNext(login == "browser" ? QByteArray("styled") : login.toUtf8());
                QVERIFY(fixture.backend.run(Backend::Action::LogIn));
                QTRY_VERIFY(fixture.shown("loginView"));
                if (login == "slow") {
                    QTRY_VERIFY(fixture.shown("loadingState"));
                } else if (login == "linking" || login == "drop") {
                    QTRY_VERIFY_WITH_TIMEOUT(loginStateIs(fixture, "Failed"), 30000);
                } else {
                    QTRY_VERIFY_WITH_TIMEOUT(fixture.item("loginWebView") && fixture.item("loginWebView")->property("shownOnce").toBool(),
                                             30000);
                    if (login == "browser") {
                        QMetaObject::invokeMethod(fixture.backend.loginController(), "openInSystemBrowser");
                        QTRY_VERIFY(loginStateIs(fixture, "WaitingForBrowser"));
                        QTRY_COMPARE(loginSite().opened.value(0).path(), QString("/next"));
                        loginSite().opened.clear();
                    }
                }
                // The page's first paint, and the fades.
                QTest::qWait(900);
            }
            fixture.settle();
            // A check's progress card appears after a moment.
            if (set.value("install").toString() == "Verifying" && !settingsPage)
                QTRY_VERIFY(fixture.shown("progress"));
            if (state.contains("edit")) {
                const QJsonObject edit = state.value("edit").toObject();
                QQuickItem *field = fixture.item(qPrintable(edit.value("field").toString()));
                QVERIFY(field);
                field->setProperty("text", edit.value("text").toString());
                QMetaObject::invokeMethod(field, "editingFinished");
            }
            if (state.contains("click")) {
                fixture.click(qPrintable(state.value("click").toString()));
                parkPointer(fixture.window);
            }
            if (state.contains("focus")) {
                QQuickItem *focused = fixture.item(qPrintable(state.value("focus").toString()));
                QVERIFY2(focused, qPrintable(where));
                focused->forceActiveFocus(Qt::TabFocusReason);
                QTRY_VERIFY2(focused->hasActiveFocus(), qPrintable(where));
                // The tooltip's delay.
                QTest::qWait(700);
            }
            if (state.contains("reveal"))
                reveal(fixture, qPrintable(state.value("reveal").toString()));

            // A dialog by the way the person opens it; "forgetMove" and
            // "startOver" are the folder's questions.
            const QString popup = state.value("popup").toString();
            const char *popupName = popup == "quit"         ? "quitDialog"
                                  : popup == "forgetMove"   ? "forgetMoveDialog"
                                  : popup == "startOver"    ? "startOverDialog"
                                                            : "shortcutOverlay";
            if (popup == "quit")
                fixture.key(Qt::Key_Q, Qt::ControlModifier);
            else if (popup == "shortcuts")
                fixture.key(Qt::Key_Question);
            else if (popup == "forgetMove")
                fixture.click("pendingMoveNoticeAction");
            else if (popup == "startOver")
                fixture.click("startOverButton");
            if (!popup.isEmpty())
                QTRY_VERIFY(fixture.popupOpen(popupName));
            fixture.settle();
            // The picture and the measurements only of a window at rest,
            // and with no popup the state did not open (a tooltip left from
            // the state before, or of a control that came under the pointer).
            QTRY_VERIFY2_WITH_TIMEOUT(atRest(fixture.window), qPrintable(where + ": still moving: " + unrest(fixture.window)), 3000);
            if (popup.isEmpty() && !state.contains("focus") && !state.contains("click"))
                for (QQuickItem *item : drawnItems(fixture.window))
                    QVERIFY2(!item->inherits("QQuickPopupItem"), qPrintable(where + ": a popup no one opened is shown"));
            // Saved first, so a failing check below can be looked at.
            if (save)
                saveShot(fixture, where);

            checkTextFits(fixture.window, where);
            const QList<ContrastResult> contrast = measureContrast(fixture.window);
            QVERIFY(!contrast.isEmpty());
            for (const ContrastResult &result : contrast)
                QVERIFY2(result.ratio >= result.required,
                         qPrintable(QString("%1: \"%2\" has contrast %3, needs %4")
                                        .arg(where, result.text)
                                        .arg(result.ratio, 0, 'f', 2)
                                        .arg(result.required)));
            // The lowest margin over the requirement, for the report.
            const auto lowest = std::min_element(contrast.begin(), contrast.end(), [](const auto &a, const auto &b) {
                return a.ratio / a.required < b.ratio / b.required;
            });
            qInfo().noquote() << QString("contrast %1: %2 texts, lowest %3 (needs %4) for %5")
                                     .arg(where).arg(contrast.size())
                                     .arg(lowest->ratio, 0, 'f', 2).arg(lowest->required).arg(lowest->text);
            if (!login.isEmpty()) {
                // The login page's own buttons, with the main page's gone.
                QVERIFY2(fixture.shown("loginBackButton"), qPrintable(where));
                QVERIFY2(!fixture.shown("primaryButton"), qPrintable(where));
                if (login == "styled") {
                    QVERIFY2(fixture.shown("systemBrowserButton"), qPrintable(where));
                    QVERIFY2(fixture.shown("helpButton"), qPrintable(where));
                }
                if (login == "linking")
                    QVERIFY2(fixture.shown("accountSiteButton"), qPrintable(where));
                if (login == "browser")
                    QVERIFY2(fixture.shown("browserButton"), qPrintable(where));
                // Back ends the login and the main page comes back (with
                // the help open, the first Back closes the help).
                fixture.click("loginBackButton");
                if (state.value("click").toString() == "helpButton") {
                    QTRY_VERIFY(!fixture.shown("loginHelp"));
                    fixture.click("loginBackButton");
                }
                // Off the button, so its tooltip does not stay for the next
                // state.
                QTest::mouseMove(fixture.window, QPoint(fixture.window->width() - 2, fixture.window->height() - 2));
                QTRY_VERIFY(fixture.backend.loginState() != Backend::LoginState::LoggingIn);
                QTRY_VERIFY(!fixture.shown("loginPage"));
                QTRY_VERIFY(fixture.shown("primaryButton"));
                QCOMPARE(fixture.backend.errorKind(), Backend::ErrorKind::NoError);
            } else if (fixture.backend.folder()->firstRun()) {
                // The first run stands in the main page's place; nothing
                // else can be done, and the one button to go on has the
                // focus when it can be pressed.
                QVERIFY2(fixture.shown("firstRunPage"), qPrintable(where));
                QVERIFY2(!fixture.shown("primaryButton"), qPrintable(where));
                QVERIFY2(fixture.backend.allowedActions().isEmpty(), qPrintable(where));
                QVERIFY2(fixture.shown("illustration"), qPrintable(where + ": the picture is gone"));
                QQuickItem *button = fixture.item("firstRunButton");
                if (button->isVisible() && button->isEnabled())
                    QVERIFY2(button->hasActiveFocus(), qPrintable(where + ": the first run's button has no focus"));
            } else if (!settingsPage) {
                // Every action the state allows has a visible button.
                for (const int action : fixture.backend.allowedActions()) {
                    if (action == int(fixture.backend.primaryAction()))
                        QVERIFY2(fixture.shown("primaryButton"), qPrintable(where));
                    else if (action == int(Backend::Action::Verify) && fixture.shown("errorFixButton"))
                        QCOMPARE(fixture.text("errorFixButton"), fixture.tr("Check files"));
                    else
                        QVERIFY2(fixture.shown(qPrintable(buttonOf(Backend::Action(action)))),
                                 qPrintable(where + ": no button for " + buttonOf(Backend::Action(action))));
                }
                QQuickItem *button = fixture.item("primaryButton");
                if (button->isEnabled() && popup.isEmpty() && !state.contains("click") && !state.contains("focus"))
                    QVERIFY2(button->hasActiveFocus(), qPrintable(where + ": the main action has no focus"));
                // The header's buttons stand apart and inside the window,
                // in either font and at the narrowest size.
                const QList<const char *> header{"shopButton", "settingsButton", "shortcutsButton"};
                for (qsizetype i = 0; i < header.size(); ++i) {
                    QVERIFY2(fixture.shown(header[i]), qPrintable(where + ": no " + header[i]));
                    const QRectF box = sceneBox(fixture.item(header[i]));
                    QVERIFY2(box.left() >= 0 && box.right() <= fixture.window->width(), qPrintable(where + ": " + header[i] + " leaves the window"));
                    for (qsizetype j = i + 1; j < header.size(); ++j)
                        QVERIFY2(!box.intersects(sceneBox(fixture.item(header[j]))),
                                 qPrintable(where + ": " + header[i] + " runs into " + header[j]));
                }
                // The content stays clear of the version line at the foot,
                // and of the notice of a newer Tavern above it.
                QRectF footer = sceneBox(fixture.item("versionLine"));
                if (fixture.shown("tavernReleaseNotice")) {
                    const QRectF notice = sceneBox(fixture.item("tavernReleaseNotice"));
                    QVERIFY2(notice.bottom() <= footer.top() && notice.right() <= fixture.window->width() - 16,
                             qPrintable(where + ": the notice of a newer Tavern does not fit at the foot"));
                    footer = notice;
                }
                // The offer to update the installed Tavern stands there too.
                if (fixture.shown("updateNotice")) {
                    const QRectF notice = sceneBox(fixture.item("updateNotice"));
                    QVERIFY2(notice.bottom() <= footer.top() && notice.right() <= fixture.window->width() - 16,
                             qPrintable(where + ": the offer to update Tavern does not fit at the foot"));
                    footer = notice;
                }
                for (const char *part : {"actions", "errorPanel", "progress"})
                    if (fixture.shown(part))
                        QVERIFY2(sceneBox(fixture.item(part)).bottom() + 8 <= footer.top(),
                                 qPrintable(where + ": " + part + " runs into the foot of the window"));
            }
            if (!popup.isEmpty()) {
                fixture.key(popup == "shortcuts" ? Qt::Key_Question : Qt::Key_Escape);
                QTRY_VERIFY(fixture.popupGone(popupName));
            }
            if (settingsPage) {
                fixture.key(Qt::Key_Escape);
                QTRY_VERIFY(fixture.shown("mainPage"));
                fixture.settle();
            }
            // The focus back on the main action, and the tooltip gone with it.
            if (state.contains("focus")) {
                QVERIFY(QMetaObject::invokeMethod(fixture.window, "focusPrimary"));
                fixture.settle();
            }
        }
        QVERIFY(fixture.backend.calls().isEmpty() || fixture.backend.calls() == QStringList(6, "logIn"));
    }

    // A downloaded Tavern on its first run: the step before the folder
    // choice offers to install it, the button asks the backend, the
    // finished install says where Tavern is and Enter goes on to the folder
    // choice; "Just run it this time" skips it. In Settings, removal asks
    // one question with two answers and Cancel, and when Tavern is gone the
    // window says so and quits.
    void thisTavernInstallAndRemove()
    {
        Fixture fixture;
        const QJsonObject downloaded{{"kind", "File"}, {"version", "0.2.0"},
                                     {"runningPath", "~/Downloads/Tavern-0.2.0-x86_64.AppImage"}, {"offer", "Install"}};
        const QJsonObject firstRun{{"firstRun", true}, {"candidate", "~/Games/Tavern"}, {"freeBytes", 312400000000.0}};
        QCOMPARE(fixture.backend.apply({{"folder", firstRun}, {"thisTavern", downloaded}}), QString());
        QCOMPARE(fixture.backend.load(QJsonObject{
                     {"selfInstall", QJsonArray{QJsonObject{{"after", 60},
                                                            {"thisTavern", QJsonObject{{"finish", true}, {"offer", "None"},
                                                                                       {"installedPath", "~/.local/lib/tavern/Tavern.AppImage"},
                                                                                       {"installedVersion", "0.2.0"}, {"commandAvailable", true}}}}}},
                     {"selfRemove", QJsonArray{QJsonObject{{"after", 60}, {"thisTavern", QJsonObject{{"finish", true}, {"installedPath", ""}}}}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.settle();
        QVERIFY(fixture.shown("installStep"));
        QVERIFY(!fixture.shown("folderCard"));
        QTRY_VERIFY(fixture.focused("installStepInstall"));
        QCOMPARE(fixture.text("installStepInstall"), QString("Install Tavern on this computer"));
        QVERIFY(fixture.shown("installStepJustRun"));
        fixture.click("installStepInstall");
        QCOMPARE(fixture.backend.calls(), QStringList{"selfInstall"});
        QVERIFY(fixture.shown("installStepBusy"));
        QTRY_VERIFY(fixture.shown("installStepContinue"));
        QVERIFY(fixture.text("installStepDetail").contains("~/.local/lib/tavern/Tavern.AppImage"));
        QVERIFY(fixture.shown("installStepCommand"));
        fixture.settle();
        saveShot(fixture, "en-default-this-tavern-installed-now");
        // Enter goes on, to the folder choice, in the same window.
        QTRY_VERIFY(fixture.focused("installStepContinue"));
        fixture.key(Qt::Key_Return);
        QTRY_VERIFY(!fixture.shown("installStep"));
        QVERIFY(fixture.shown("folderCard"));

        // Declined: the step goes, nothing is asked of the backend.
        QCOMPARE(fixture.backend.apply({{"thisTavern", downloaded}}), QString());
        QTRY_VERIFY(fixture.shown("installStep"));
        fixture.click("installStepJustRun");
        QTRY_VERIFY(!fixture.shown("installStep"));
        QVERIFY(fixture.shown("folderCard"));
        QCOMPARE(fixture.backend.calls(), QStringList{"selfInstall"});

        // Removal from Settings.
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{}},
                                        {"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"},
                                                            {"installedVersion", "37.0.2.256589"}, {"availableVersion", "37.0.2.256589"}}},
                                        {"thisTavern", QJsonObject{{"kind", "InstalledCopy"}, {"version", "0.2.0"},
                                                                   {"runningPath", "~/.local/lib/tavern/Tavern.AppImage"},
                                                                   {"installedPath", "~/.local/lib/tavern/Tavern.AppImage"},
                                                                   {"installedVersion", "0.2.0"}}}}),
                 QString());
        fixture.settle();
        fixture.key(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(fixture.shown("settingsPage"));
        reveal(fixture, "thisTavernRemove");
        fixture.click("thisTavernRemove");
        QTRY_VERIFY(fixture.popupOpen("removeTavernDialog"));
        fixture.settle();
        QVERIFY(fixture.shown("removeTavernKeepGame"));
        QVERIFY(fixture.shown("removeTavernWithGame"));
        QVERIFY(fixture.shown("removeTavernCancel"));
        QVERIFY(fixture.focused("removeTavernCancel"));
        checkTextFits(fixture.window, "this-tavern-remove-question");
        saveShot(fixture, "en-default-this-tavern-remove-question");
        fixture.key(Qt::Key_Escape);
        QTRY_VERIFY(fixture.popupGone("removeTavernDialog"));
        QCOMPARE(fixture.backend.calls(), QStringList{"selfInstall"});

        QSignalSpy quit(fixture.engine.get(), &QQmlEngine::quit);
        fixture.click("thisTavernRemove");
        QTRY_VERIFY(fixture.popupOpen("removeTavernDialog"));
        fixture.settle();
        fixture.click("removeTavernWithGame");
        QCOMPARE(fixture.backend.calls(), QStringList({"selfInstall", "selfRemoveWithGame", "selfRemove"}));
        QTRY_COMPARE(fixture.text("removeTavernTitle"), QString("Tavern is removed from this computer"));
        QVERIFY(fixture.text("removeTavernBody").contains("closes now"));
        QCOMPARE(fixture.text("removeTavernCancel"), QString("Close Tavern"));
        fixture.settle();
        checkTextFits(fixture.window, "this-tavern-removed");
        saveShot(fixture, "en-default-this-tavern-removed");
        QCOMPARE(quit.count(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(quit.count(), 1, 8000);
    }

    // The first run's first page is the right one: while the check of how
    // this Tavern is installed is out, neither the folder choice nor the
    // install step shows (watched at every frame and every millisecond);
    // a slow answer brings the offer, and a check that never answers lets
    // the folder choice show once the wait's bound has passed.
    void firstRunWaitsForTheInstallOffer_data()
    {
        QTest::addColumn<int>("answerAfter");
        QTest::addColumn<int>("bound");
        QTest::newRow("slow answer") << 1200 << 4000;
        // Longer than the window takes to start, so the wait is seen.
        QTest::newRow("no answer") << -1 << 2500;
    }
    void firstRunWaitsForTheInstallOffer()
    {
        QFETCH(int, answerAfter);
        QFETCH(int, bound);
        Fixture fixture;
        const QJsonObject downloaded{{"kind", "File"}, {"version", "0.2.0"},
                                     {"runningPath", "~/Downloads/Tavern-0.2.0-x86_64.AppImage"}, {"offer", "Install"}};
        QJsonArray start;
        if (answerAfter >= 0)
            start.append(QJsonObject{{"after", answerAfter}, {"thisTavern", downloaded}});
        QCOMPARE(fixture.backend.load(QJsonObject{{"start", start}}), QString());
        // From before the wait starts, so no time measured is longer than
        // the time that really passed.
        QElapsedTimer since;
        since.start();
        QCOMPARE(fixture.backend.apply({{"folder", QJsonObject{{"firstRun", true}, {"candidate", "~/Games/Tavern"}, {"freeBytes", 312400000000.0}}},
                                        {"thisTavern", QJsonObject{{"expect", bound}}}}),
                 QString());
        QVERIFY(fixture.load());
        fixture.backend.begin();

        qint64 folderAt = -1;
        qint64 stepAt = -1;
        bool waitingShown = false;
        const auto look = [&] {
            if (folderAt < 0 && fixture.shown("folderCard"))
                folderAt = since.elapsed();
            if (stepAt < 0 && fixture.shown("installStep"))
                stepAt = since.elapsed();
            waitingShown = waitingShown || fixture.shown("firstRunWaiting");
        };
        const QMetaObject::Connection frames = QObject::connect(fixture.window, &QQuickWindow::afterAnimating, fixture.window, look);
        QTimer often;
        QObject::connect(&often, &QTimer::timeout, look);
        often.start(1);
        QTRY_VERIFY_WITH_TIMEOUT(answerAfter >= 0 ? stepAt >= 0 : folderAt >= 0, bound + 3000);
        fixture.settle();
        look();
        QObject::disconnect(frames);
        often.stop();
        if (answerAfter >= 0) {
            QVERIFY2(folderAt < 0, qPrintable(QString("the folder choice showed at %1 ms, before the offer").arg(folderAt)));
            QVERIFY2(stepAt >= answerAfter, qPrintable(QString("the step showed at %1 ms").arg(stepAt)));
            QVERIFY(waitingShown);
            QTRY_VERIFY(fixture.focused("installStepInstall"));
        } else {
            // The bound is a coarse timer, which may fire up to 5% early
            // (Qt::CoarseTimer, https://doc.qt.io/qt-6/qt.html#TimerType-enum).
            QVERIFY2(folderAt >= bound * 95 / 100,
                     qPrintable(QString("the folder choice showed at %1 ms, before the %2 ms bound").arg(folderAt).arg(bound)));
            QVERIFY(stepAt < 0);
            QVERIFY(!fixture.shown("firstRunWaiting"));
        }
    }

    void realLoginPicture()
    {
        // Run by bin/readme-screenshots --online, in a throwaway HOME: the
        // README's picture of the login view with Battle.net's own page, as
        // `tavern open` loads it (the login library's own address, no test
        // site). The system browser and xdg-mime are the recorders of the
        // other pictures. Nothing is typed, clicked or sent in the page.
        if (qEnvironmentVariable("TAVERN_APP_REAL_LOGIN") != "1")
            QSKIP("only with TAVERN_APP_REAL_LOGIN=1 (bin/readme-screenshots --online)");
        QJsonObject set;
        for (const QJsonValue value : readJson(sourceRoot + "/tests/app/states.json").value("states").toArray())
            if (value.toObject().value("name").toString() == "login-page")
                set = value.toObject().value("set").toObject();
        QVERIFY(!set.isEmpty());
        Fixture fixture;
        QVERIFY(fixture.load());
        QCOMPARE(fixture.backend.apply({{"set", set}, {"folder", QJsonObject()}}), QString());
        LoginSite &site = loginSite();
        tavern::login::BridgeOptions options;
        options.callbackSocketPath = site.dir.path() + "/login.socket";
        options.xdgMime = site.mime;
        auto provider = std::make_unique<tavern::app::WebLogin>(loginLibrary->bridge(), options);
        provider->setProfile(site.profile());
        fixture.backend.setLoginProvider(std::move(provider));
        parkPointer(fixture.window);
        QVERIFY(fixture.backend.run(Backend::Action::LogIn));
        QTRY_VERIFY(fixture.shown("loginView"));
        QTRY_VERIFY_WITH_TIMEOUT(fixture.item("loginWebView") && fixture.item("loginWebView")->property("shownOnce").toBool(),
                                 60000);
        QObject *controller = fixture.backend.loginController();
        QVERIFY(loginStateIs(fixture, "Browsing"));

        // At rest: the page's scripts have drawn the form and nothing moves
        // but a text cursor (a few pixels) over three grabs a second apart.
        QQuickItem *web = fixture.item("loginWebView");
        QImage before;
        int still = 0;
        int seconds = 0;
        for (; still < 3; ++seconds) {
            QVERIFY2(seconds < 60, "the login page did not come to rest within a minute");
            QTest::qWait(1000);
            const QImage frame = grabWholeFrame(fixture.window).copy(sceneBox(web).toAlignedRect());
            int changed = 0;
            if (frame.size() == before.size())
                for (int y = 0; y < frame.height(); ++y)
                    for (int x = 0; x < frame.width(); ++x)
                        changed += frame.pixel(x, y) != before.pixel(x, y);
            still = frame.size() == before.size() && changed < 400 ? still + 1 : 0;
            before = frame;
        }
        const QString host = controller->property("currentHost").toString();
        qInfo().noquote() << "real login page:" << host << "title:" << web->property("title").toString()
                          << "language:" << web->property("profile").value<QObject *>()->property("httpAcceptLanguage").toString()
                          << "at rest after" << seconds << "s";
        QVERIFY2(host.endsWith(".battle.net"), qPrintable(host));
        QVERIFY(controller->property("currentSecure").toBool());
        QCOMPARE(controller->property("notice").toInt(), 0);
        QVERIFY(loginStateIs(fixture, "Browsing"));
        QTRY_VERIFY2_WITH_TIMEOUT(atRest(fixture.window), qPrintable(unrest(fixture.window)), 3000);
        saveShot(fixture, "en-default-login-page");
    }

    void sharpAtScaleTwo()
    {
        // Run by tests/app/run with TAVERN_APP_SCALE=2: the whole window,
        // picture included, rendered at twice the pixels.
        if (qEnvironmentVariable("TAVERN_APP_SCALE") != "2")
            QSKIP("only with TAVERN_APP_SCALE=2");
        Fixture fixture;
        QCOMPARE(fixture.backend.apply({{"set", QJsonObject{{"install", "Installed"}, {"login", "LoggedIn"},
                                                             {"installedVersion", "37.0.2.256589"},
                                                             {"availableVersion", "37.0.2.256589"}}}}),
                 QString());
        QVERIFY(fixture.load());
        QCOMPARE(fixture.window->devicePixelRatio(), 2.0);
        fixture.settle();
        const QImage image = grabWholeFrame(fixture.window);
        QCOMPARE(image.size(), QSize(1920, 1200));
        // The picture's device pixels match the file's: no upscaling.
        QQuickItem *picture = fixture.item("illustrationImage");
        QCOMPARE(picture->width() * 2, picture->property("sourceSize").toSize().width());
        saveShot(fixture, "en-default-ready@2x");
        for (const ContrastResult &result : measureContrast(fixture.window))
            QVERIFY2(result.ratio >= result.required,
                     qPrintable(QString("\"%1\" has contrast %2, needs %3")
                                    .arg(result.text).arg(result.ratio, 0, 'f', 2).arg(result.required)));
    }

private:
    static QString buttonOf(Backend::Action action)
    {
        switch (action) {
        case Backend::Action::LogIn: return "logInButton";
        case Backend::Action::LogOut: return "logOutButton";
        case Backend::Action::Verify: return "verifyButton";
        default: return "primaryButton";
        }
    }

    // Scrolls the settings page until the item is in view, as the page does
    // for the keyboard focus.
    // What a screen reader says for the item.
    static QString accessibleName(QQuickItem *item)
    {
        QAccessibleInterface *accessible = item ? QAccessible::queryAccessibleInterface(item) : nullptr;
        return accessible ? accessible->text(QAccessible::Name) : QString();
    }

    static void reveal(Fixture &fixture, const char *name)
    {
        QQuickItem *item = fixture.item(name);
        QVERIFY2(item, name);
        QQuickItem *page = fixture.item("settingsPage");
        QVERIFY(QMetaObject::invokeMethod(page, "reveal", Q_ARG(QVariant, QVariant::fromValue(item))));
        fixture.settle();
    }

    static void saveShot(Fixture &fixture, const QString &name)
    {
        const QString directory = qEnvironmentVariable("TAVERN_APP_SCREENSHOTS");
        if (directory.isEmpty())
            return;
        QDir().mkpath(directory);
        const QImage image = grabWholeFrame(fixture.window);
        QVERIFY2(!image.isNull(), qPrintable(name));
        QVERIFY2(image.save(directory + "/" + name + ".png"), qPrintable(name));
        // The README's marked pictures of this state, when asked for.
        const QString callouts = tavern::test::drawCallouts(fixture.window, image, name, fixture.theme->accent(), directory);
        QVERIFY2(callouts.isEmpty(), qPrintable(callouts));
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
    // Qt WebEngine's GPU side (the login page) looks for a display of its
    // own (EGL, GLX): without these it finds none.
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qunsetenv("QT_STYLE_OVERRIDE");
    qunsetenv("QT_IM_MODULE");
    qunsetenv("QT_SCALE_FACTOR");
    if (qEnvironmentVariable("TAVERN_APP_SCALE") == "2")
        qputenv("QT_SCALE_FACTOR", "2");
    // As `tavern open`: the login library, and Qt WebEngine with it, before
    // the application exists.
    QString error;
    std::unique_ptr<tavern::app::LoginLibrary> library = tavern::app::LoginLibrary::load(TAVERN_LOGIN_LIBRARY, &error);
    if (!library)
        qFatal("%s", qPrintable(error));
    library->prepareProcess();
    loginLibrary = library.get();
    QGuiApplication app(argc, argv);
    loginLibrary->bridge().registerQmlTypes();
    AppTests tests;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_app.moc"
