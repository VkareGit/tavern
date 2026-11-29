// SPDX-License-Identifier: GPL-3.0-or-later
#include "loginlibrary.h"

#include <QFile>
#include <QFileInfo>

#include <dlfcn.h>
#include <unistd.h>

#include <climits>

namespace tavern::app {

QString LoginLibrary::besideProgram()
{
    // Not QCoreApplication::applicationDirPath: no application exists yet.
    char buffer[PATH_MAX];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    if (length <= 0)
        return {};
    const QString program = QFile::decodeName(QByteArray(buffer, length));
    return QFileInfo(program).absolutePath() + QLatin1Char('/') + QLatin1String(login::pluginFileName);
}

std::unique_ptr<LoginLibrary> LoginLibrary::load(const QString &path, QString *error)
{
    if (!QFileInfo::exists(path)) {
        *error = QStringLiteral("%1 is missing").arg(path);
        return nullptr;
    }
    // RTLD_LOCAL: the library's symbols stay its own (it exports only the
    // two entry points anyway).
    void *handle = ::dlopen(QFile::encodeName(path).constData(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *why = ::dlerror();
        *error = QStringLiteral("%1 cannot be loaded: %2").arg(path, QString::fromLocal8Bit(why ? why : "unknown error"));
        return nullptr;
    }
    auto prepare = reinterpret_cast<TavernLoginPrepare>(::dlsym(handle, login::prepareSymbol));
    auto bridge = reinterpret_cast<TavernLoginBridge>(::dlsym(handle, login::bridgeSymbol));
    login::LoginBridge *made = bridge ? bridge(login::bridgeVersion) : nullptr;
    if (!prepare || !made) {
        *error = QStringLiteral("%1 is not the login library of this Tavern").arg(path);
        ::dlclose(handle);
        return nullptr;
    }
    std::unique_ptr<LoginLibrary> library(new LoginLibrary);
    library->m_handle = handle;
    library->m_path = path;
    library->m_prepare = prepare;
    library->m_bridge = made;
    return library;
}

LoginLibrary::~LoginLibrary()
{
    // Never unloaded: Qt WebEngine and the QML types registered from it live
    // until the process ends, and its resources and meta-objects may still
    // be referenced during Qt's own shutdown.
}

void LoginLibrary::prepareProcess()
{
    m_prepare();
}

} // namespace tavern::app
