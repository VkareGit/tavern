// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Loading the login area's library (src/login/loginbridge.h) into the
// window program: dlopen of libtavern-login.so next to the program, before
// the QGuiApplication exists, so Qt WebEngine is set up in time and is
// never loaded by the headless commands.

#include "loginbridge.h"

#include <QString>

#include <memory>

namespace tavern::app {

class LoginLibrary {
public:
    // Loads the library at `path` and resolves its entry points; null with
    // `error` set when it is missing or does not fit (another version of
    // the bridge, a missing symbol). Nothing of Qt is needed yet.
    static std::unique_ptr<LoginLibrary> load(const QString &path, QString *error);
    // The library next to the running program (/proc/self/exe), so
    // /usr/bin/tavern finds /usr/lib/tavern/libtavern-login.so.
    static QString besideProgram();

    ~LoginLibrary();
    LoginLibrary(const LoginLibrary &) = delete;
    LoginLibrary &operator=(const LoginLibrary &) = delete;

    // Qt WebEngine's process-wide setup; call once, before the
    // QGuiApplication.
    void prepareProcess();
    login::LoginBridge &bridge() { return *m_bridge; }
    QString path() const { return m_path; }

private:
    LoginLibrary() = default;

    void *m_handle = nullptr;
    QString m_path;
    TavernLoginPrepare m_prepare = nullptr;
    login::LoginBridge *m_bridge = nullptr;
};

} // namespace tavern::app
