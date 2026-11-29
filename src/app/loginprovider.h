#pragma once

// The seam between the window's backend and the Battle.net login (task 35),
// which lives in src/login and is not part of this area.
//
// RealBackend owns one LoginProvider. Pressing "Log in" calls start(); the
// backend shows LoggingIn until finished() comes, and decides "logged in"
// only from the token file afterwards (src/game tokenFilePresent), never
// from the provider's word. While LoggingIn, Main.qml loads component()
// into its login slot (objectName "loginSlot") with controller() set as the
// item's "controller" property, so the login's own QML (src/login
// LoginView.qml with its LoginController) appears inside the window.
//
// Wiring the real login, for whoever does it:
//  - a provider class (in src/login or here) that wraps LoginController:
//    component() = login::loginViewUrl, controller() = the controller,
//    setProfile() forwards, start()/cancel() forward, and finished() is
//    emitted when the controller's state becomes LoggedIn, Cancelled or
//    Failed (with its message and detail);
//  - main() calls login::prepareProcess() before the QGuiApplication and
//    login::registerQmlTypes() after it (loginmodule.h);
//  - RealBackend::Options::login gets the provider instead of the
//    placeholder below.
// Logging out stays the backend's: it removes the token file (src/game
// removeTokenFile) on its file thread.

#include "gameprofile.h"

#include <QObject>
#include <QString>
#include <QUrl>

#include <optional>

namespace tavern::app {

struct LoginOutcome {
    enum class End { LoggedIn, Cancelled, Failed };
    End end = End::Failed;
    // In English, for the error's details; empty when there is nothing to say.
    QString message;
};

class LoginProvider : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    // False for the placeholder: the window then says that logging in is
    // not there yet instead of offering a login that cannot work.
    virtual bool available() const = 0;
    virtual QUrl component() const { return {}; }
    virtual QObject *controller() { return nullptr; }
    // Who the token is written for: the game directory and the user the
    // game will run as. Set by the backend before every start().
    virtual void setProfile(const std::optional<game::GameProfile> &profile) = 0;
    // Exactly one finished() follows each start(), never from inside it.
    virtual void start() = 0;
    virtual void cancel() = 0;

signals:
    void finished(const tavern::app::LoginOutcome &outcome);
};

// Until the login of task 35 is wired in: says so at once.
class UnavailableLogin final : public LoginProvider {
    Q_OBJECT

public:
    using LoginProvider::LoginProvider;

    bool available() const override { return false; }
    void setProfile(const std::optional<game::GameProfile> &) override {}
    void start() override;
    void cancel() override;

private:
    std::optional<LoginOutcome> m_pending;
};

} // namespace tavern::app
