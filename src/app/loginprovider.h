// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The seam between the window's backend and the Battle.net login (task 35),
// which lives in src/login and is not part of this area.
//
// RealBackend owns one LoginProvider. Pressing "Log in" calls start(); the
// backend shows LoggingIn until finished() comes, and decides "logged in"
// only from the token file afterwards (src/game tokenFilePresent), never
// from the provider's word. While LoggingIn, Main.qml shows its login page
// and loads component() into it (the Loader "loginSlot") with controller()
// set as the item's "controller" property, so the login's own QML (src/login
// LoginView.qml with its LoginController) appears inside the window.
//
// The real provider is WebLogin (weblogin.h), over the login library the
// program loads at start (loginlibrary.h); without that library (a build
// without Qt WebEngine, a test) the placeholder below says so.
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
    // The login's own view already told the user why it failed and what to
    // do, and the user left it; the window then shows no second error.
    bool explained = false;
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
    // The cosmetic style on Battle.net's page (a setting; src/login
    // pagestyle.h). Ignored by a provider without a page.
    virtual void setPageStyle(bool) {}

signals:
    void finished(const tavern::app::LoginOutcome &outcome);
};

// Without the login library (it is missing or could not be loaded): says so
// at once.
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
