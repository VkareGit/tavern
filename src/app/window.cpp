#include "window.h"

#include "backend.h"
#include "theme.h"
#include "translator.h"

#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QUrl>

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

int runWindow(int &argc, char **argv, const std::function<std::unique_ptr<Backend>()> &makeBackend)
{
    QGuiApplication app(argc, argv);
    app.setApplicationName("tavern");
    // Matches the window to tavern.desktop, so the compositor (Wayland app
    // id) and the launcher pick up the installed icon.
    app.setDesktopFileName("tavern");
    app.setWindowIcon(QIcon::fromTheme("tavern", QIcon(":/tavern/app/icons/tavern.svg")));

    // Installed before anything is translated.
    Translator translator;
    app.installTranslator(&translator);
    Theme theme;
    const std::unique_ptr<Backend> backend = makeBackend();
    if (!backend)
        return 1;

    QQmlApplicationEngine engine;
    prepareEngine(engine, *backend, theme, translator);
    engine.load(QUrl(mainQmlUrl));
    if (engine.rootObjects().isEmpty())
        return 1;
    return app.exec();
}

} // namespace tavern::app
