// SPDX-License-Identifier: GPL-3.0-or-later
// The entry points of libtavern-login.so (../loginbridge.h).

#include "loginbridge.h"
#include "logincontroller.h"
#include "loginmodule.h"

namespace {

using tavern::login::LoginController;

class Bridge final : public tavern::login::LoginBridge {
public:
    void registerQmlTypes() override { tavern::login::registerQmlTypes(); }
    QUrl viewUrl() const override { return QUrl(QString::fromLatin1(tavern::login::loginViewUrl)); }
    QString catalogDirectory() const override { return QString::fromLatin1(tavern::login::catalogDirectory); }

    QObject *createController(const tavern::login::BridgeOptions &options, QObject *parent) override
    {
        LoginController::Options made;
        made.shapeRecordPath = options.shapeRecordPath;
        if (!options.loginUrl.isEmpty())
            made.policy.loginUrl = options.loginUrl;
        if (!options.siteDomains.isEmpty())
            made.policy.siteDomains = options.siteDomains;
        if (!options.identityProviderDomains.isEmpty())
            made.policy.identityProviderDomains = options.identityProviderDomains;
        if (!options.accountHost.isEmpty())
            made.policy.accountHost = options.accountHost;
        if (options.allowPlainHttp)
            made.policy.requireHttps = false;
        if (!options.callbackSocketPath.isEmpty())
            made.callbackSocketPath = options.callbackSocketPath;
        if (!options.xdgMime.isEmpty())
            made.xdgMime = options.xdgMime;
        return new LoginController(made, parent);
    }

    void setProfile(QObject *controller, const std::optional<tavern::game::GameProfile> &profile) override
    {
        if (auto *login = qobject_cast<LoginController *>(controller))
            login->setProfile(profile);
    }
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) void tavern_login_prepare()
{
    tavern::login::prepareProcess();
}

__attribute__((visibility("default"))) tavern::login::LoginBridge *tavern_login_bridge(int version)
{
    if (version != tavern::login::bridgeVersion)
        return nullptr;
    static Bridge bridge;
    return &bridge;
}

} // extern "C"
