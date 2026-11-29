// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Putting the window together: the same setup for the program and for the
// offscreen tests, so the tests load exactly what the user would see.

#include <functional>
#include <memory>

class QQmlEngine;

namespace tavern::app {

class Backend;
class LoginLibrary;
class Theme;
class Translator;

// The window's root document inside the compiled-in resources.
inline constexpr const char *mainQmlUrl = "qrc:/tavern/app/qml/Main.qml";

// The QML, the catalogs and the icon live in this static library's
// resources, which a program linking it has to pull in explicitly.
void initResources();

// Sets the Material style, registers the Backend enums for QML ("import
// Tavern"), hands the three objects to QML and retranslates on every
// language change. Call before loading mainQmlUrl.
void prepareEngine(QQmlEngine &engine, Backend &backend, Theme &theme, Translator &translator);

// A second catalog (the login area's) follows the same language and
// retranslates the same engine.
void followTranslator(QQmlEngine &engine, Translator &translator);

// The window program: QGuiApplication, Omarchy's theme and language, the
// backend from makeBackend (called once the application exists), the event
// loop. Returns the exit status. For `tavern open`, once a real backend
// exists; nothing calls it with the fake one. `login`, when the login
// library was loaded (loginlibrary.h; its prepareProcess() already ran),
// registers its QML types and its catalog before anything is loaded.
int runWindow(int &argc, char **argv, const std::function<std::unique_ptr<Backend>()> &makeBackend,
              LoginLibrary *login = nullptr);

} // namespace tavern::app
