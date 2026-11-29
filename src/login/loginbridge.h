// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The window's way into the login area (task 35) without linking Qt
// WebEngine into the tavern program.
//
// Qt WebEngine is large: linked into `tavern`, the dynamic loader maps and
// relocates it on every start, also for `tavern version` and the other
// headless commands, which never show a page (measured on this machine:
// about 45 ms more per start, 11.5 ms -> 59 ms for a program that only
// starts a QCoreApplication). So the window's part of the login is a
// library of its own, libtavern-login.so, next to the program (build/ in the
// checkout, /usr/lib/tavern when installed), and only `tavern open` loads it,
// with dlopen, before its QGuiApplication exists. The program itself links
// no Qt WebEngine library (bin/test checks with readelf).
//
// The library exports two C functions (and nothing else, see
// plugin/exports.map):
//
//   tavern_login_prepare()          Qt WebEngine's process-wide setup
//                                   (loginmodule.h prepareProcess); before
//                                   the QGuiApplication
//   tavern_login_bridge(version)    the LoginBridge below, or null when the
//                                   library was built for another version of
//                                   this interface
//
// Everything that crosses is a Qt type, a plain struct of this repository
// (game::GameProfile) or the interface below; both sides are built from the
// same tree with the same compiler, and the window talks to the controller
// it gets back through Qt's meta-object system only (properties, invokable
// methods, the `changed` signal), never through LoginController's C++ type.
// src/app/weblogin.h is that side.

#include "gameprofile.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

namespace tavern::login {

inline constexpr int bridgeVersion = 1;
inline constexpr const char *pluginFileName = "libtavern-login.so";
inline constexpr const char *prepareSymbol = "tavern_login_prepare";
inline constexpr const char *bridgeSymbol = "tavern_login_bridge";

// LoginController's Options in plain types. Empty fields keep the real
// Battle.net values; the tests point the login at a fake site.
struct BridgeOptions {
    // Where the callback's shape (field names only) is recorded once;
    // empty: not recorded.
    QString shapeRecordPath;
    // Testing aids.
    QUrl loginUrl;
    QStringList siteDomains;
    QStringList identityProviderDomains;
    QString accountHost;
    bool allowPlainHttp = false;
    QString callbackSocketPath;
    QString xdgMime;
};

class LoginBridge {
public:
    virtual ~LoginBridge() = default;
    // Registers "import Tavern.Login" and the area's resources; once the
    // application exists, before any QML that shows the login is loaded.
    virtual void registerQmlTypes() = 0;
    // The login view (LoginView.qml) and the directory of its translation
    // catalogs (src/app Translator reads them).
    virtual QUrl viewUrl() const = 0;
    virtual QString catalogDirectory() const = 0;
    // A new LoginController (a QObject the caller owns through `parent`).
    virtual QObject *createController(const BridgeOptions &options, QObject *parent) = 0;
    // LoginController::setProfile on a controller made above.
    virtual void setProfile(QObject *controller, const std::optional<game::GameProfile> &profile) = 0;
};

} // namespace tavern::login

extern "C" {
using TavernLoginPrepare = void (*)();
using TavernLoginBridge = tavern::login::LoginBridge *(*)(int version);
}
