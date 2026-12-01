// SPDX-License-Identifier: GPL-3.0-or-later
#include "window.h"

#include "backend.h"
#include "loginlibrary.h"
#include "theme.h"
#include "translator.h"

#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QStyleHints>
#include <QUrl>

#include <memory>

// Q_INIT_RESOURCE expands to a declaration that must sit in the global
// namespace.
static void initAppResources()
{
    Q_INIT_RESOURCE(app);
    Q_INIT_RESOURCE(illustrations);
}

namespace tavern::app {

void initResources()
{
    initAppResources();
}

void prepareEngine(QQmlEngine &engine, Backend &backend, Theme &theme, Translator &translator)
{
    initResources();
    // The style can only be set before the first Controls import; a second
    // engine (each window test makes one) must not try again.
    if (QQuickStyle::name() != QLatin1String("Material"))
        QQuickStyle::setStyle("Material");
    static const bool registered = [] {
        qmlRegisterUncreatableType<Backend>("Tavern", 1, 0, "Backend",
                                            "the backend is handed to QML by the program");
        qmlRegisterUncreatableType<Settings>("Tavern", 1, 0, "Settings", "settings belong to the backend");
        qmlRegisterUncreatableType<FolderState>("Tavern", 1, 0, "FolderState", "the folder state belongs to the backend");
        qmlRegisterUncreatableType<ThisTavern>("Tavern", 1, 0, "ThisTavern", "how Tavern is installed belongs to the backend");
        qmlRegisterUncreatableType<TavernUpdate>("Tavern", 1, 0, "TavernUpdate", "updating Tavern belongs to the backend");
        qmlRegisterUncreatableMetaObject(SettingsIssue::staticMetaObject, "Tavern", 1, 0, "SettingsIssue",
                                         "issues come from the settings");
        qmlRegisterUncreatableMetaObject(SettingsValues::staticMetaObject, "Tavern", 1, 0, "SettingsValues",
                                         "values come from the settings");
        return true;
    }();
    Q_UNUSED(registered);
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("translator", &translator);
}

void followTranslator(QQmlEngine &engine, Translator &translator)
{
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
}

int runWindow(int &argc, char **argv, const std::function<std::unique_ptr<Backend>()> &makeBackend, LoginLibrary *login)
{
    QGuiApplication app(argc, argv);
    // The window is dark whatever the desktop's theme; asked of the
    // platform so what follows it (Qt WebEngine's pages, where the platform
    // passes it on) is dark too.
    QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
    app.setApplicationName("tavern");
    // Matches the window to tavern.desktop, so the compositor (Wayland app
    // id) and the launcher pick up the installed icon.
    app.setDesktopFileName("tavern");
    // The installed theme icon (hicolor/*/apps/tavern) when there is one;
    // else the PNG exports compiled in, which need no SVG icon plugin.
    QIcon builtIn;
    for (const int size : {32, 64, 128, 256})
        builtIn.addFile(QStringLiteral(":/tavern/app/icons/tavern-%1.png").arg(size), QSize(size, size));
    app.setWindowIcon(QIcon::fromTheme("tavern", builtIn));

    // Installed before anything is translated.
    Translator translator;
    app.installTranslator(&translator);
    std::unique_ptr<Translator> loginStrings;
    if (login) {
        login->bridge().registerQmlTypes();
        loginStrings = std::make_unique<Translator>(QString(), login->bridge().catalogDirectory());
        app.installTranslator(loginStrings.get());
    }
    Theme theme;
    const std::unique_ptr<Backend> backend = makeBackend();
    if (!backend)
        return 1;

    QQmlApplicationEngine engine;
    prepareEngine(engine, *backend, theme, translator);
    if (loginStrings)
        followTranslator(engine, *loginStrings);
    engine.load(QUrl(mainQmlUrl));
    if (engine.rootObjects().isEmpty())
        return 1;
    return app.exec();
}

} // namespace tavern::app
