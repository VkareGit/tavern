// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7, fact 4 (Nazwa użytkownika), card doc-8 F1/F3 and
// decision-10; see gameprofile.h.

#include "gameprofile.h"

#include <QDir>
#include <QLatin1StringView>

#include <pwd.h>
#include <unistd.h>

#include <vector>

namespace tavern::game {

GameResult<GameUser> gameUserFrom(const std::optional<QByteArray> &userVariable,
                                  const std::optional<QByteArray> &passwdName)
{
    if (userVariable) {
        if (!QByteArrayView(*userVariable).isValidUtf8())
            return makeFailure(GameError::Unsupported, QStringLiteral("the USER variable is not UTF-8"));
        return GameUser(QString::fromUtf8(*userVariable), GameUser::Source::UserVariable);
    }
    if (passwdName) {
        if (!QByteArrayView(*passwdName).isValidUtf8())
            return makeFailure(GameError::Unsupported, QStringLiteral("the passwd user name is not UTF-8"));
        return GameUser(QString::fromUtf8(*passwdName), GameUser::Source::PasswdEntry);
    }
    // Mono's own last resort (the string is in libmonobdwgc-2.0.so).
    return GameUser(QStringLiteral("somebody"), GameUser::Source::Fallback);
}

GameResult<GameUser> currentGameUser()
{
    std::optional<QByteArray> user;
    if (qEnvironmentVariableIsSet("USER"))
        user = qgetenv("USER");

    std::optional<QByteArray> passwd;
    long suggested = sysconf(_SC_GETPW_R_SIZE_MAX);
    std::vector<char> buffer(suggested > 0 ? static_cast<std::size_t>(suggested) : 16384);
    struct passwd entry {};
    struct passwd *found = nullptr;
    // getpwuid_r rather than getpwuid: the latter's static buffer is shared
    // with any other thread looking up users.
    if (getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found) == 0 && found && found->pw_name)
        passwd = QByteArray(found->pw_name);
    return gameUserFrom(user, passwd);
}

GameResult<GameProfile> makeGameProfile(const QString &gameDirectory, const QString &homeRoot, GameUser user)
{
    if (!QDir::isAbsolutePath(gameDirectory) || !QDir::isAbsolutePath(homeRoot))
        return makeFailure(GameError::Unsupported,
                           QLatin1StringView("game profile: both directories must be absolute paths"));
    return GameProfile{QDir::cleanPath(gameDirectory), QDir::cleanPath(homeRoot), std::move(user)};
}

} // namespace tavern::game
