// SPDX-License-Identifier: GPL-3.0-or-later
#include "loginmodule.h"

#include "logincontroller.h"

#include <QQmlEngine>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>

// Q_INIT_RESOURCE expands to a declaration that must sit in the global
// namespace.
static void initLoginResources()
{
    Q_INIT_RESOURCE(login);
}

namespace tavern::login {

void prepareProcess()
{
    QtWebEngineQuick::initialize();
}

void initResources()
{
    initLoginResources();
}

void registerQmlTypes()
{
    initResources();
    static const bool registered = [] {
        qmlRegisterUncreatableType<LoginController>("Tavern.Login", 1, 0, "LoginController",
                                                    "the login controller is handed to QML by the program");
        return true;
    }();
    Q_UNUSED(registered);
}

} // namespace tavern::login
