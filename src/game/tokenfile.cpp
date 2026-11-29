// Written from card doc-7, facts 3, 4 and 7 and check 5; see tokenfile.h.

#include "tokenfile.h"

#include "atomicfile.h"
#include "tokencipher.h"

#include <QFile>
#include <QLatin1StringView>

#include <cerrno>
#include <cstring>

#include <sys/stat.h>
#include <unistd.h>

namespace tavern::game {

QString tokenFilePath(const QString &gameDirectory)
{
    return gameDirectory + QLatin1StringView("/token");
}

GameStatus writeTokenFile(const GameProfile &profile, const LoginToken &token)
{
    const auto encrypted = encryptToken(token, profile.user.name());
    if (!encrypted)
        return encrypted.failure();
    // 0600: the file is as good as the token, since the key follows from the
    // user name alone.
    return writeFileAtomically(tokenFilePath(profile.gameDirectory), encrypted->bytes(), 0600);
}

GameStatus removeTokenFile(const QString &gameDirectory)
{
    const QString path = tokenFilePath(gameDirectory);
    if (::unlink(QFile::encodeName(path).constData()) == 0)
        return {};
    const int error = errno;
    if (error == ENOENT)
        return {};
    return makeFailure(GameError::FileError,
                       path + QLatin1StringView(": cannot remove: ") + QString::fromLocal8Bit(std::strerror(error)));
}

bool tokenFilePresent(const QString &gameDirectory)
{
    struct stat info {};
    if (::lstat(QFile::encodeName(tokenFilePath(gameDirectory)).constData(), &info) != 0)
        return false;
    return S_ISREG(info.st_mode) && info.st_size > 0 && info.st_size % 16 == 0;
}

} // namespace tavern::game
