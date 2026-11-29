// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Putting the login area into a program (task 35). The window program
// (src/app) loads it through these calls; nothing here is specific to the
// tests, which use the same calls.
//
// Written from no outside source but Qt's documentation: the order of the
// calls is Qt WebEngine's documented requirement that
// QtWebEngineQuick::initialize() run before the QGuiApplication exists
// (https://doc.qt.io/qt-6/qtwebenginequick-module.html); the rest is the
// project's own design for task 35.
//
//   int main(int argc, char **argv) {
//       tavern::login::prepareProcess();          // before QGuiApplication
//       QGuiApplication app(argc, argv);
//       tavern::login::registerQmlTypes();         // "import Tavern.Login"
//       tavern::app::Translator loginStrings({}, tavern::login::catalogDirectory);
//       app.installTranslator(&loginStrings);
//       tavern::login::LoginController login({});
//       login.setProfile(profile);                 // the GameProfile of src/game
//       engine.rootContext()->setContextProperty("login", &login);
//       // QML: LoginView { controller: login } from loginViewUrl
//   }

namespace tavern::login {

// The view's QML and the catalogs inside this static library's resources.
inline constexpr const char *loginViewUrl = "qrc:/tavern/login/qml/LoginView.qml";
inline constexpr const char *qmlDirectoryUrl = "qrc:/tavern/login/qml";
inline constexpr const char *catalogDirectory = ":/tavern/login/i18n";

// Qt WebEngine's process-wide setup. Must run before the QGuiApplication is
// created (QtWebEngineQuick::initialize shares the OpenGL contexts).
void prepareProcess();

// Registers LoginController's enums for QML as "Tavern.Login" and pulls in
// the resources. Call once the application exists, before loading QML that
// imports Tavern.Login.
void registerQmlTypes();

void initResources();

} // namespace tavern::login
