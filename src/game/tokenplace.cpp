// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7 fact 3, card doc-8 F1 and the installer's
// transaction; see tokenplace.h for the rule, the lock and the recognition
// (second review R5, R6, R13, R19).

#include "tokenplace.h"

#include "gameprofile.h"
#include "secret.h"
#include "tokencipher.h"

#include <QLatin1StringView>

#include <cerrno>
#include <cstring>
#include <optional>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace tavern::game {

namespace {

QString errnoText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

Failure fileFailure(const QString &path, const char *what, int error)
{
    return makeFailure(GameError::FileError, path + QLatin1StringView(": ") + QLatin1StringView(what) + QLatin1StringView(": ") + errnoText(error));
}

Failure leftAlone(const QString &path, const char *what)
{
    return makeFailure(GameError::NotTavern, path + QLatin1StringView(" ") + QLatin1StringView(what) + QLatin1StringView("; it is left as it is"));
}

QByteArray native(const QString &path)
{
    return QFile::encodeName(path);
}

QString legacyPath(const QString &game)
{
    return game + u'/' + QLatin1StringView(tokenLinkName);
}

// The text of the link at `path`, or nullopt when it is not a link.
std::optional<QByteArray> linkText(const QString &path)
{
    QByteArray text(4096, Qt::Uninitialized);
    const ssize_t length = ::readlink(native(path).constData(), text.data(), std::size_t(text.size()));
    if (length < 0)
        return std::nullopt;
    text.truncate(length);
    return text;
}

bool isTokenLink(const QString &path, const QString &game)
{
    const auto text = linkText(path);
    return text && *text == tokenLinkText(game);
}

// The bytes of the regular file at `path` when it is a login saved for
// `userName` (this process's user's file, of a saved token's size, that
// decrypts to a token: isTokenFileFor, the check logout makes); `info` gets
// its fstat. nullopt for anything else.
std::optional<SecretBytes> savedTokenAt(const QString &path, QStringView userName, struct stat &info)
{
    const int fd = ::open(native(path).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;
    std::optional<SecretBytes> result;
    if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid() && info.st_size > 0
        && info.st_size <= off_t(maxSavedTokenFileBytes)) {
        SecretBytes bytes(maxSavedTokenFileBytes);
        std::size_t length = 0;
        while (length < maxSavedTokenFileBytes) {
            const ssize_t got = ::read(fd, bytes.writableBuffer() + length, maxSavedTokenFileBytes - length);
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                break;
            length += std::size_t(got);
        }
        bytes.setSize(length);
        if (isTokenFileFor(bytes.bytes(), userName))
            result = std::move(bytes);
    }
    ::close(fd);
    return result;
}

bool sameFile(const struct stat &a, const struct stat &b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

bool newer(const struct stat &a, const struct stat &b)
{
    return a.st_mtim.tv_sec != b.st_mtim.tv_sec ? a.st_mtim.tv_sec > b.st_mtim.tv_sec : a.st_mtim.tv_nsec > b.st_mtim.tv_nsec;
}

void checkpoint(QStringView point)
{
    if (testing::tokenCheckpoint)
        testing::tokenCheckpoint(point);
}

GameResult<QString> currentUserName()
{
    auto user = currentGameUser();
    if (!user)
        return user.failure();
    return user->name();
}

// `replacing`: the regular token file recognised at that name, which the
// link may replace (it must still be the same file); any other regular file
// there is left alone.
GameStatus placeLink(const QString &directory, const QString &gameDirectory, const struct stat *replacing = nullptr)
{
    const QByteArray path = native(tokenplace_detail::cleanAbsolute(directory) + u'/' + QLatin1StringView(tokenLinkName));
    const QByteArray text = tokenLinkText(gameDirectory);
    struct stat status{};
    if (::lstat(path.constData(), &status) == 0) {
        if (S_ISLNK(status.st_mode)) {
            if (isTokenLink(QFile::decodeName(path), gameDirectory))
                return {};
        } else if (!(replacing && S_ISREG(status.st_mode) && sameFile(status, *replacing))) {
            return makeFailure(GameError::NotTavern, QFile::decodeName(path) + QLatin1StringView(" is not the token link; it is left as it is"));
        }
    }
    // A new link under a temporary name, renamed over the old one.
    const QByteArray part = path + ".tavern-part";
    ::unlink(part.constData());
    if (::symlink(text.constData(), part.constData()) != 0)
        return fileFailure(QFile::decodeName(part), "cannot make the link", errno);
    if (::rename(part.constData(), path.constData()) != 0) {
        const int error = errno;
        ::unlink(part.constData());
        return fileFailure(QFile::decodeName(path), "cannot place the link", error);
    }
    return {};
}

} // namespace

GameResult<TokenLock> TokenLock::take(const QString &gameDirectory)
{
    const QString parent = QFileInfo(tokenplace_detail::cleanAbsolute(gameDirectory)).absolutePath();
    const int fd = ::open(native(parent).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT)
            return makeFailure(GameError::NotFound, parent + QLatin1StringView(": the directory does not exist"));
        return fileFailure(parent, "cannot open", errno);
    }
    while (::flock(fd, LOCK_EX) != 0) {
        if (errno == EINTR)
            continue;
        const int error = errno;
        ::close(fd);
        return fileFailure(parent, "cannot lock for the login token", error);
    }
    return TokenLock(fd);
}

TokenLock::TokenLock(TokenLock &&other) noexcept : m_fd(other.m_fd)
{
    other.m_fd = -1;
}

TokenLock::~TokenLock()
{
    if (m_fd >= 0)
        ::close(m_fd);
}

GameStatus placeTokenLink(const QString &directory, const QString &gameDirectory)
{
    return placeLink(directory, gameDirectory);
}

GameStatus adoptLegacyToken(const QString &gameDirectory)
{
    const auto user = currentUserName();
    if (!user)
        return user.failure();
    return adoptLegacyToken(gameDirectory, user.value());
}

GameStatus adoptLegacyToken(const QString &gameDirectory, QStringView userName)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    const QString legacy = legacyPath(game);
    struct stat status{};
    if (::lstat(native(legacy).constData(), &status) != 0)
        return errno == ENOENT ? GameStatus{} : fileFailure(legacy, "cannot inspect", errno);
    // A link: Tavern's own, or one the installer does not follow; nothing
    // to adopt either way.
    if (S_ISLNK(status.st_mode))
        return {};
    const auto lock = TokenLock::take(game);
    if (!lock)
        return lock.failure();
    if (::lstat(native(legacy).constData(), &status) != 0)
        return errno == ENOENT ? GameStatus{} : fileFailure(legacy, "cannot inspect", errno);
    if (S_ISLNK(status.st_mode))
        return {};
    if (!S_ISREG(status.st_mode))
        return leftAlone(legacy, "is not a token file");
    // Recognised before anything changes.
    struct stat read{};
    const auto bytes = savedTokenAt(legacy, userName, read);
    if (!bytes)
        return leftAlone(legacy, "is not a login Tavern saved for this user (move it out of the game directory and log in again)");
    const QString store = tokenStorePath(game);
    struct stat beside{};
    bool write = true;
    if (::lstat(native(store).constData(), &beside) == 0) {
        if (!S_ISREG(beside.st_mode) || beside.st_uid != ::geteuid())
            return leftAlone(store, "is not a token file Tavern wrote");
        // The newer of the two is the login (tokenplace.h).
        write = newer(read, beside);
    } else if (errno != ENOENT) {
        return fileFailure(store, "cannot inspect", errno);
    }
    // A new file, 0600 from its first byte, never the old one renamed with
    // its old mode.
    if (write)
        if (const GameStatus written = writeFileAtomically(store, bytes->bytes(), 0600); !written)
            return written;
    // The name still holds the file read; the link replaces it in one step.
    if (::lstat(native(legacy).constData(), &status) != 0 || !sameFile(status, read))
        return leftAlone(legacy, "changed while it was being adopted");
    return placeLink(game, game, &read);
}

GameStatus storeToken(const QString &gameDirectory, std::span<const unsigned char> encrypted)
{
    const auto user = currentUserName();
    if (!user)
        return user.failure();
    return storeToken(gameDirectory, encrypted, user.value());
}

GameStatus storeToken(const QString &gameDirectory, std::span<const unsigned char> encrypted, QStringView userName)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    const auto lock = TokenLock::take(game);
    if (!lock)
        return lock.failure();
    struct stat status{};
    const bool gameThere = ::lstat(native(game).constData(), &status) == 0 && S_ISDIR(status.st_mode);
    const QString legacy = legacyPath(game);
    // What the link will replace, recognised before anything is written: a
    // link, or this user's token of the earlier rule.
    std::optional<struct stat> replacing;
    if (gameThere && ::lstat(native(legacy).constData(), &status) == 0 && !S_ISLNK(status.st_mode)) {
        if (!S_ISREG(status.st_mode))
            return leftAlone(legacy, "is not a token file");
        struct stat read{};
        if (!savedTokenAt(legacy, userName, read))
            return leftAlone(legacy, "is not a login Tavern saved for this user (move it out of the game directory and log in again)");
        replacing = read;
    }
    if (const GameStatus written = writeFileAtomically(tokenStorePath(game), encrypted, 0600); !written)
        return written;
    checkpoint(u"stored");
    if (!gameThere)
        return {};
    return placeLink(game, game, replacing ? &*replacing : nullptr);
}

GameStatus forgetToken(const QString &gameDirectory)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    const auto user = currentUserName();
    if (!user)
        return user.failure();
    const auto lock = TokenLock::take(game);
    if (!lock) {
        if (lock.failure().kind == GameError::NotFound)
            return {};
        return lock.failure();
    }
    // Both places are recognised before either is removed.
    QList<QString> remove;
    const QString store = tokenStorePath(game);
    struct stat status{};
    if (::lstat(native(store).constData(), &status) == 0) {
        if (!tokenplace_detail::looksLikeToken(status) || status.st_uid != ::geteuid())
            return leftAlone(store, "is not a token Tavern wrote");
        remove.append(store);
    }
    const QString legacy = legacyPath(game);
    if (::lstat(native(legacy).constData(), &status) == 0) {
        if (S_ISLNK(status.st_mode)) {
            if (!isTokenLink(legacy, game))
                return leftAlone(legacy, "is a link Tavern did not make");
        } else {
            struct stat read{};
            if (!savedTokenAt(legacy, user.value(), read))
                return leftAlone(legacy, "is not a token Tavern wrote");
            remove.append(legacy);
        }
    }
    for (const QString &path : std::as_const(remove))
        if (::unlink(native(path).constData()) != 0 && errno != ENOENT)
            return fileFailure(path, "cannot remove", errno);
    return {};
}

GameResult<TokenReach> ensureTokenReachable(const QString &gameDirectory)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    struct stat status{};
    if (::stat(native(game).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return TokenReach::None;
    const auto lock = TokenLock::take(game);
    if (!lock)
        return lock.failure();
    const QString legacy = legacyPath(game);
    struct stat beside{};
    const bool saved = ::lstat(native(tokenStorePath(game)).constData(), &beside) == 0 && tokenplace_detail::looksLikeToken(beside);
    if (::lstat(native(legacy).constData(), &status) != 0) {
        if (errno != ENOENT)
            return fileFailure(legacy, "cannot inspect", errno);
        if (!saved)
            return TokenReach::None;
        // Tavern's own link is gone (a tree copied by hand, a cleaning
        // tool): put back, no new login needed.
        if (const GameStatus placed = placeLink(game, game); !placed)
            return placed.failure();
        return TokenReach::Repaired;
    }
    if (S_ISLNK(status.st_mode)) {
        if (!isTokenLink(legacy, game))
            return leftAlone(legacy, "is a link Tavern did not make, so the game would not read the saved login");
        return saved ? TokenReach::Reachable : TokenReach::None;
    }
    if (tokenplace_detail::looksLikeToken(status))
        return TokenReach::Reachable;
    return leftAlone(legacy, "is not a token file, so the game would not read the saved login");
}

} // namespace tavern::game
