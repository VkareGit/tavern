// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7 facts 4 and 8 and src/game/tokenplace.h; see
// loginstatus.h.

#include "loginstatus.h"

#include "tokenplace.h"

#include <QDir>

namespace tavern::login {

namespace {

QString sentenceFor(const game::SavedLogin &login)
{
    const QString &reason = login.reason;
    switch (login.state) {
    case game::SavedLoginState::Saved:
        if (reason == QLatin1String("link-missing"))
            return QStringLiteral("A login is saved and can be read for you. The game folder's link to it is missing; "
                                  "Tavern puts it back when the game starts.");
        return QStringLiteral("A login is saved and can be read for you.");
    case game::SavedLoginState::None:
        return QStringLiteral("No login is saved. Log in from the Tavern window.");
    case game::SavedLoginState::Damaged:
        break;
    }
    if (reason == QLatin1String("unreadable"))
        return QStringLiteral("A saved login is there, but it cannot be read for you: it was saved for another user name, "
                              "or it is damaged (%1). Move it out of the folder, then log in again.")
            .arg(login.path);
    if (reason == QLatin1String("cut-short"))
        return QStringLiteral("The saved login is cut short, so it cannot be read (%1). Move it out of the folder, then log in again.")
            .arg(login.path);
    if (reason == QLatin1String("other-owner"))
        return QStringLiteral("The saved login belongs to another user of this computer, so it cannot be read for you (%1).")
            .arg(login.path);
    if (reason == QLatin1String("foreign-link"))
        return QStringLiteral("The game folder's login link leads somewhere Tavern did not put it, so the game would not read "
                              "Tavern's login (%1). Move it out of the game folder, then log in again.")
            .arg(login.path);
    if (reason == QLatin1String("not-a-file"))
        return QStringLiteral("Something that is not a saved login is where Tavern keeps one (%1). Move it out of the folder, "
                              "then log in again.")
            .arg(login.path);
    return QStringLiteral("Tavern cannot look at the saved login (%1). Check that you may read the folder.").arg(login.path);
}

QString nameOf(game::SavedLoginState state)
{
    switch (state) {
    case game::SavedLoginState::Saved: return QStringLiteral("saved");
    case game::SavedLoginState::None: return QStringLiteral("none");
    case game::SavedLoginState::Damaged: return QStringLiteral("damaged");
    }
    return QStringLiteral("damaged");
}

int exitCodeOf(game::SavedLoginState state)
{
    switch (state) {
    case game::SavedLoginState::Saved: return loginSavedExit;
    case game::SavedLoginState::None: return loginNoneExit;
    case game::SavedLoginState::Damaged: return loginDamagedExit;
    }
    return loginDamagedExit;
}

LoginStatusResult resultOf(const QString &gameDirectory, const game::SavedLogin &login)
{
    LoginStatusResult result;
    result.exitCode = exitCodeOf(login.state);
    result.sentence = sentenceFor(login);
    result.json = QJsonObject{{QStringLiteral("command"), QStringLiteral("login-status")},
                              {QStringLiteral("gameDir"), gameDirectory},
                              {QStringLiteral("state"), nameOf(login.state)},
                              {QStringLiteral("reason"), login.reason},
                              {QStringLiteral("path"), login.path},
                              {QStringLiteral("message"), result.sentence}};
    return result;
}

} // namespace

LoginStatusResult loginStatus(const QString &gameDirectory)
{
    const QString game = QDir::cleanPath(QDir(gameDirectory).absolutePath());
    return resultOf(game, game::savedLogin(game));
}

LoginStatusResult loginStatus(const QString &gameDirectory, QStringView userName)
{
    const QString game = QDir::cleanPath(QDir(gameDirectory).absolutePath());
    return resultOf(game, game::savedLogin(game, userName));
}

} // namespace tavern::login
