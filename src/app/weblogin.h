// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The real LoginProvider (task 35): src/login's LoginController, reached
// through the login library's bridge (src/login/loginbridge.h) and Qt's
// meta-object system only, so the window area compiles and links without
// Qt WebEngine.
//
// How the controller's states map onto the provider's one finished() per
// start():
//   Browsing, WaitingForBrowser   the login runs; the window shows its page
//   LoggedIn                      the view shows "Logged in" for a moment,
//                                 then the provider acknowledges and ends
//                                 with LoggedIn (success moves on by itself)
//   Cancelled                     acknowledged at once; ends Cancelled
//   Failed                        stays: the view says what went wrong and
//                                 offers what can be done (try again, the
//                                 system browser, the account site); "Try
//                                 again" goes back to Browsing within the
//                                 same login. Only when the user leaves
//                                 (Back) does it end, Failed with
//                                 `explained`, so the window shows no second
//                                 error for what the view already said.
//   Idle                          the end of the login (once it is still
//                                 Idle after the call that set it)
// cancel() (the window's Cancel action, or quitting) cancels and ends at
// once.

#include "loginbridge.h"
#include "loginprovider.h"

#include <QPointer>
#include <QTimer>

namespace tavern::app {

class WebLogin final : public LoginProvider {
    Q_OBJECT

public:
    WebLogin(login::LoginBridge &bridge, const login::BridgeOptions &options, QObject *parent = nullptr);
    ~WebLogin() override;

    bool available() const override { return true; }
    QUrl component() const override;
    QObject *controller() override { return m_controller; }
    void setProfile(const std::optional<game::GameProfile> &profile) override;
    void start() override;
    void cancel() override;
    void setPageStyle(bool enabled) override;

    // How long "Logged in" stays on screen before the window moves on.
    static constexpr int successPauseMs = 1200;

private slots:
    // The controller's `changed` signal, connected by name.
    void controllerChanged();

private:
    int stateValue(const char *name) const;
    void invoke(const char *method);
    void end(LoginOutcome outcome);

    login::LoginBridge &m_bridge;
    QPointer<QObject> m_controller;
    bool m_active = false;
    bool m_ending = false;
    std::optional<LoginOutcome> m_last;
    QTimer m_successPause;
};

} // namespace tavern::app
