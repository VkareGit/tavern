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

// What stands at one of the token's two places (third review T19: the
// same recognition for login, adoption, logout and the launch check).
enum class Entry : quint8 {
    Absent,
    // <game>/token as Tavern's own link (only where a game is named).
    TavernLink,
    // Any other symbolic link.
    OtherLink,
    // A regular file of this user that decrypts to a token for the user.
    Token,
    // Anything else: a directory, a file of other bytes or another user.
    Other,
};

struct Found {
    Entry entry = Entry::Absent;
    struct stat info{};
};

// `linkGame`: the game directory whose link is expected at `path` (empty
// for the token file beside it, where no link is Tavern's).
GameResult<Found> classify(const QString &path, QStringView userName, const QString &linkGame = {})
{
    Found found;
    if (::lstat(native(path).constData(), &found.info) != 0) {
        if (errno == ENOENT)
            return found;
        return fileFailure(path, "cannot inspect", errno);
    }
    if (S_ISLNK(found.info.st_mode)) {
        found.entry = !linkGame.isEmpty() && isTokenLink(path, linkGame) ? Entry::TavernLink : Entry::OtherLink;
        return found;
    }
    struct stat read{};
    if (S_ISREG(found.info.st_mode) && savedTokenAt(path, userName, read) && sameFile(read, found.info)) {
        found.entry = Entry::Token;
        found.info = read;
        return found;
    }
    found.entry = Entry::Other;
    return found;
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
    const QFileInfo game(tokenplace_detail::cleanAbsolute(gameDirectory));
    const QString parent = game.absolutePath();
    const QByteArray gameName = native(game.fileName());
    const int fd = ::open(native(parent).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT)
            return makeFailure(GameError::NotFound, parent + QLatin1StringView(": the directory does not exist"));
        return fileFailure(parent, "cannot open", errno);
    }
    // The game directory as it is in the directory this waits for.
    struct stat before{};
    const bool gameBefore = ::fstatat(fd, gameName.constData(), &before, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(before.st_mode);
    checkpoint(u"locking");
    while (::flock(fd, LOCK_EX) != 0) {
        if (errno == EINTR)
            continue;
        const int error = errno;
        ::close(fd);
        return fileFailure(parent, "cannot lock for the login token", error);
    }
    // Third review T13: a folder move holds this lock on the old folder
    // until its old contents are gone, so a waiter that gets it afterwards
    // must not act on the old place. The directory locked must still be
    // the one the path names, and still hold the game directory it held.
    struct stat held{}, named{}, after{};
    const bool samePlace = ::fstat(fd, &held) == 0 && ::stat(native(parent).constData(), &named) == 0 && held.st_dev == named.st_dev
                           && held.st_ino == named.st_ino;
    const bool gameStill = !gameBefore || (::fstatat(fd, gameName.constData(), &after, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(after.st_mode));
    if (!samePlace || !gameStill) {
        ::close(fd);
        return makeFailure(GameError::Moved, parent + QLatin1StringView(": the folder was moved while this waited for its login lock (")
                                                 + (samePlace ? game.fileName() + QLatin1StringView(" is no longer in it")
                                                              : QStringLiteral("the path now names another directory or none"))
                                                 + QLatin1StringView("); nothing was changed. Try again in the folder's new place"));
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
    // Both places recognised before anything changes (third review T19).
    struct stat read{};
    const auto bytes = savedTokenAt(legacy, userName, read);
    if (!bytes)
        return leftAlone(legacy, "is not a login Tavern saved for this user (move it out of the game directory and log in again)");
    const QString store = tokenStorePath(game);
    const auto beside = classify(store, userName);
    if (!beside)
        return beside.failure();
    if (beside->entry != Entry::Absent && beside->entry != Entry::Token)
        return makeFailure(GameError::NotTavern, store + QLatin1StringView(" is not a login Tavern saved for this user; neither it nor ") + legacy
                                                     + QLatin1StringView(" was changed (move it out of ") + QFileInfo(store).absolutePath()
                                                     + QLatin1StringView(" and run again)"));
    // The newer of the two is the login (tokenplace.h).
    const bool write = beside->entry == Entry::Absent || newer(read, beside->info);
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
    // The file beside the game directory too (third review T19): only a
    // login Tavern saved for this user is replaced.
    const QString store = tokenStorePath(game);
    const auto beside = classify(store, userName);
    if (!beside)
        return beside.failure();
    if (beside->entry != Entry::Absent && beside->entry != Entry::Token)
        return leftAlone(store, "is not a login Tavern saved for this user (move it away and log in again)");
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
    // Both places are recognised before either is removed, with the check
    // logout makes (a login of this user that decrypts).
    QList<QString> remove;
    const QString store = tokenStorePath(game);
    const auto beside = classify(store, user.value());
    if (!beside)
        return beside.failure();
    if (beside->entry == Entry::Token)
        remove.append(store);
    else if (beside->entry != Entry::Absent)
        return leftAlone(store, "is not a token Tavern wrote");
    const QString legacy = legacyPath(game);
    const auto inGame = classify(legacy, user.value(), game);
    if (!inGame)
        return inGame.failure();
    if (inGame->entry == Entry::Token)
        remove.append(legacy);
    else if (inGame->entry == Entry::OtherLink)
        return leftAlone(legacy, "is a link Tavern did not make");
    else if (inGame->entry == Entry::Other)
        return leftAlone(legacy, "is not a token Tavern wrote");
    // Second review R19, the rest: a failure after one removal says what
    // was removed.
    QStringList removed;
    for (const QString &path : std::as_const(remove)) {
        if (::unlink(native(path).constData()) == 0 || errno == ENOENT) {
            removed.append(path);
            continue;
        }
        const int error = errno;
        Failure failure = fileFailure(path, "cannot remove", error);
        failure.message += removed.isEmpty() ? QStringLiteral("; nothing was removed")
                                             : QStringLiteral("; %1 was removed, so the login is gone from there").arg(removed.join(QLatin1String(", ")));
        return failure;
    }
    return {};
}

namespace {

// ensureTokenReachable, and with `repair` false inspectTokenReach: the
// same answer without the lock and without putting anything back.
GameResult<TokenReach> reachOf(const QString &gameDirectory, bool repair)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    struct stat status{};
    if (::stat(native(game).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return TokenReach::None;
    const auto user = currentUserName();
    if (!user)
        return user.failure();
    std::optional<TokenLock> lock;
    if (repair) {
        auto taken = TokenLock::take(game);
        if (!taken)
            return taken.failure();
        lock.emplace(std::move(taken).value());
    }
    // Reachable means a file that decrypts to a login of this user (second
    // review R13), not merely a file of a token's size.
    const auto beside = classify(tokenStorePath(game), user.value());
    if (!beside)
        return beside.failure();
    const bool saved = beside->entry == Entry::Token;
    const QString legacy = legacyPath(game);
    const auto inGame = classify(legacy, user.value(), game);
    if (!inGame)
        return inGame.failure();
    switch (inGame->entry) {
    case Entry::Absent:
        if (!saved)
            return TokenReach::None;
        if (!repair)
            return TokenReach::LinkMissing;
        // Tavern's own link is gone (a tree copied by hand, a cleaning
        // tool): put back, no new login needed.
        if (const GameStatus placed = placeLink(game, game); !placed)
            return placed.failure();
        return TokenReach::Repaired;
    case Entry::TavernLink:
        return saved ? TokenReach::Reachable : TokenReach::None;
    case Entry::Token:
        return TokenReach::Reachable;
    case Entry::OtherLink:
        return leftAlone(legacy, "is a link Tavern did not make, so the game would not read the saved login");
    case Entry::Other:
        break;
    }
    return leftAlone(legacy, "is not a login Tavern saved for this user, so the game would not read the saved login");
}

} // namespace

namespace {

// Why an entry that classify() calls Other is not a login of this user,
// from its lstat or fstat (the names of SavedLogin::reason).
QString whyNotALogin(const struct stat &info)
{
    if (!S_ISREG(info.st_mode) || info.st_size > off_t(maxSavedTokenFileBytes))
        return QStringLiteral("not-a-file");
    if (info.st_uid != ::geteuid())
        return QStringLiteral("other-owner");
    if (info.st_size <= 0 || info.st_size % 16 != 0)
        return QStringLiteral("cut-short");
    return QStringLiteral("unreadable");
}

SavedLogin answer(SavedLoginState state, const QString &path, QString reason = {})
{
    return SavedLogin{state, std::move(reason), path};
}

} // namespace

SavedLogin savedLogin(const QString &gameDirectory)
{
    const auto user = currentUserName();
    if (!user)
        return answer(SavedLoginState::Damaged, tokenplace_detail::cleanAbsolute(gameDirectory), QStringLiteral("cannot-inspect"));
    return savedLogin(gameDirectory, user.value());
}

SavedLogin savedLogin(const QString &gameDirectory, QStringView userName)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    // The file beside the game directory first: a login before the first
    // install lives there with no game directory yet.
    const QString store = tokenStorePath(game);
    const auto beside = classify(store, userName);
    if (!beside)
        return answer(SavedLoginState::Damaged, store, QStringLiteral("cannot-inspect"));
    if (beside->entry == Entry::OtherLink)
        return answer(SavedLoginState::Damaged, store, QStringLiteral("not-a-file"));
    if (beside->entry == Entry::Other)
        return answer(SavedLoginState::Damaged, store, whyNotALogin(beside->info));
    const bool saved = beside->entry == Entry::Token;
    struct stat status{};
    if (::stat(native(game).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return saved ? answer(SavedLoginState::Saved, store) : answer(SavedLoginState::None, store);
    // Then what the game opens: <game>/token.
    const QString legacy = legacyPath(game);
    const auto inGame = classify(legacy, userName, game);
    if (!inGame)
        return answer(SavedLoginState::Damaged, legacy, QStringLiteral("cannot-inspect"));
    switch (inGame->entry) {
    case Entry::Absent:
        return saved ? answer(SavedLoginState::Saved, store, QStringLiteral("link-missing")) : answer(SavedLoginState::None, store);
    case Entry::TavernLink:
        return saved ? answer(SavedLoginState::Saved, store) : answer(SavedLoginState::None, store);
    case Entry::Token:
        return answer(SavedLoginState::Saved, legacy);
    case Entry::OtherLink:
        return answer(SavedLoginState::Damaged, legacy, QStringLiteral("foreign-link"));
    case Entry::Other:
        break;
    }
    return answer(SavedLoginState::Damaged, legacy, whyNotALogin(inGame->info));
}

GameResult<TokenReach> ensureTokenReachable(const QString &gameDirectory)
{
    return reachOf(gameDirectory, true);
}

GameResult<TokenReach> inspectTokenReach(const QString &gameDirectory)
{
    return reachOf(gameDirectory, false);
}

} // namespace tavern::game
