// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7, facts 3, 4 and 7 and check 5, and draft DRAFT-41
// (logout acts only on a game directory and a login Tavern saved); see
// tokenfile.h.

#include "tokenfile.h"

#include "atomicfile.h"
#include "logincallback.h"
#include "tokencipher.h"
#include "tokenplace.h"

#include <QDir>
#include <QFile>
#include <QLatin1StringView>
#include <QRegularExpression>

#include <cerrno>
#include <cstring>
#include <memory>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::game {

namespace {

constexpr char tokenName[] = "token";

class Descriptor {
public:
    explicit Descriptor(int fd) : m_fd(fd) {}
    ~Descriptor()
    {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
    int get() const { return m_fd; }

private:
    int m_fd;
};

QString errnoText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

Failure notTavern(const QString &path, const char *why)
{
    return makeFailure(GameError::NotTavern,
                       path + QLatin1StringView(": ") + QLatin1StringView(why) + QLatin1StringView("; nothing was removed"));
}

// What the file open at `fd` is, for `userName`; `info` is its fstat.
TokenFileKind kindOfOpenFile(int fd, const struct stat &info, QStringView userName)
{
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid() || info.st_size <= 0
        || info.st_size > static_cast<off_t>(maxSavedTokenFileBytes))
        return TokenFileKind::Other;
    SecretBytes bytes(maxSavedTokenFileBytes);
    std::size_t length = 0;
    while (length < maxSavedTokenFileBytes) {
        const ssize_t got = ::read(fd, bytes.writableBuffer() + length, maxSavedTokenFileBytes - length);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        length += static_cast<std::size_t>(got);
    }
    bytes.setSize(length);
    return isTokenFileFor(bytes.bytes(), userName) ? TokenFileKind::Tavern : TokenFileKind::Other;
}

} // namespace

QString tokenFilePath(const QString &gameDirectory)
{
    return gameDirectory + QLatin1StringView("/token");
}

GameStatus writeTokenFile(const GameProfile &profile, const LoginToken &token)
{
    const auto encrypted = encryptToken(token, profile.user.name());
    if (!encrypted)
        return encrypted.failure();
    // Beside the game directory, 0600 (the file is as good as the token,
    // since the key follows from the user name alone), with <game>/token the
    // link to it when the game directory is there (tokenplace.h).
    return storeToken(profile.gameDirectory, encrypted->bytes(), profile.user.name());
}

GameDirectoryKind gameDirectoryKind(const QString &gameDirectory)
{
    if (gameDirectory.isEmpty() || !QDir::isAbsolutePath(gameDirectory))
        return GameDirectoryKind::Unrecognised;
    struct stat info {};
    // The directory itself may be a symlink the user made (a game on
    // another disk); what is inside it is checked without following.
    if (::stat(QFile::encodeName(gameDirectory).constData(), &info) != 0)
        return errno == ENOENT ? GameDirectoryKind::Missing : GameDirectoryKind::Unrecognised;
    if (!S_ISDIR(info.st_mode))
        return GameDirectoryKind::Unrecognised;
    struct stat state {};
    if (::lstat(QFile::encodeName(gameDirectory + QLatin1StringView("/.tavern/install.json")).constData(), &state) == 0
        && S_ISREG(state.st_mode))
        return GameDirectoryKind::Installed;
    // The token, and the temporary file writeFileAtomically leaves only if
    // it was killed in the middle of a write.
    static const QRegularExpression temporary(QStringLiteral("^\\.token\\.tmp-[A-Za-z0-9]{6}$"));
    const QStringList entries = QDir(gameDirectory).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QString &entry : entries)
        if (entry != QLatin1StringView(tokenName) && !temporary.match(entry).hasMatch())
            return GameDirectoryKind::Unrecognised;
    return GameDirectoryKind::LoginOnly;
}

namespace {

// One place a token may be (tokenplace.h): a name in a directory.
struct TokenPlace {
    QString directory;
    QByteArray name;
    // The text of the token's link, when a link is expected there: that
    // link is not a token and is passed over; any other link is Other
    // (second review R19: a link that leads to another saved login is not
    // "no token").
    QByteArray link;
};

QList<TokenPlace> tokenPlaces(const QString &gameDirectory)
{
    const QFileInfo store(tokenStorePath(gameDirectory));
    return {TokenPlace{store.absolutePath(), QFile::encodeName(store.fileName()), {}},
            TokenPlace{QDir::cleanPath(QDir(gameDirectory).absolutePath()), QByteArray(tokenName), tokenLinkText(gameDirectory)}};
}

// What is at one place; `fd` gets the open file of a Tavern token, `info`
// its fstat.
TokenFileKind inspect(int directory, const TokenPlace &place, QStringView userName, int *fd, struct stat *info)
{
    *fd = ::openat(directory, place.name.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (*fd < 0) {
        if (errno == ENOENT)
            return TokenFileKind::Absent;
        // ELOOP: a symlink. Only the token's own link (its exact text)
        // leads to the other place.
        if (errno == ELOOP && !place.link.isEmpty()) {
            QByteArray text(4096, Qt::Uninitialized);
            const ssize_t length = ::readlinkat(directory, place.name.constData(), text.data(), std::size_t(text.size()));
            if (length >= 0 && QByteArrayView(text.constData(), length) == QByteArrayView(place.link))
                return TokenFileKind::Absent;
        }
        return TokenFileKind::Other;
    }
    if (::fstat(*fd, info) != 0)
        return TokenFileKind::Other;
    return kindOfOpenFile(*fd, *info, userName);
}

} // namespace

TokenFileKind tokenFileKind(const QString &gameDirectory, QStringView userName)
{
    TokenFileKind kind = TokenFileKind::Absent;
    for (const TokenPlace &place : tokenPlaces(gameDirectory)) {
        const Descriptor directory(::open(QFile::encodeName(place.directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (directory.get() < 0)
            continue;
        int fd = -1;
        struct stat info {};
        const TokenFileKind here = inspect(directory.get(), place, userName, &fd, &info);
        const Descriptor file(fd);
        if (here == TokenFileKind::Other)
            return here;
        if (here == TokenFileKind::Tavern)
            kind = here;
    }
    return kind;
}

GameResult<bool> removeTokenFile(const QString &gameDirectory, QStringView userName)
{
    switch (gameDirectoryKind(gameDirectory)) {
    case GameDirectoryKind::Unrecognised:
        return notTavern(gameDirectory, "not a Tavern game directory (no install state, and other files than the login)");
    case GameDirectoryKind::Missing:
        // A login before the first install lives beside where the game
        // directory will be (tokenplace.h), under a name only Tavern uses.
    case GameDirectoryKind::Installed:
    case GameDirectoryKind::LoginOnly:
        break;
    }
    // Under the token lock (tokenplace.h): no login or adoption replaces
    // a file between its check and its removal (second review R19).
    const auto lock = TokenLock::take(gameDirectory);
    if (!lock) {
        if (lock.failure().kind == GameError::NotFound)
            return false;
        return lock.failure();
    }
    // Both places are checked before anything is removed: a refusal
    // removes nothing.
    struct Found {
        std::unique_ptr<Descriptor> directory;
        std::unique_ptr<Descriptor> file;
        struct stat info {};
        TokenPlace place;
    };
    std::vector<Found> found;
    for (const TokenPlace &place : tokenPlaces(gameDirectory)) {
        auto directory = std::make_unique<Descriptor>(::open(QFile::encodeName(place.directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (directory->get() < 0) {
            if (errno == ENOENT)
                continue;
            return makeFailure(GameError::FileError, place.directory + QLatin1StringView(": cannot open: ") + errnoText(errno));
        }
        int fd = -1;
        struct stat info {};
        const TokenFileKind kind = inspect(directory->get(), place, userName, &fd, &info);
        auto file = std::make_unique<Descriptor>(fd);
        const QString path = place.directory + u'/' + QFile::decodeName(place.name);
        if (kind == TokenFileKind::Other)
            return notTavern(path, "not a login Tavern saved for this user");
        if (kind == TokenFileKind::Tavern)
            found.push_back(Found{std::move(directory), std::move(file), info, place});
    }
    if (testing::tokenCheckpoint)
        testing::tokenCheckpoint(u"checked");
    // What was removed, not what was found: the result says whether a
    // login was taken away.
    bool removed = false;
    // Second review R19, the rest: when the second of two cannot go, the
    // message says that the first one did.
    QStringList gone;
    const auto partly = [&gone](Failure failure) {
        if (!gone.isEmpty()) {
            failure.message.replace(QLatin1StringView("; nothing was removed"), QString());
            failure.message += QStringLiteral("; %1 was removed, so the login is gone from there").arg(gone.join(QLatin1StringView(", ")));
        }
        return failure;
    };
    for (const Found &one : found) {
        const QString path = one.place.directory + u'/' + QFile::decodeName(one.place.name);
        // The name still names the file just checked.
        struct stat named {};
        if (::fstatat(one.directory->get(), one.place.name.constData(), &named, AT_SYMLINK_NOFOLLOW) != 0
            || named.st_dev != one.info.st_dev || named.st_ino != one.info.st_ino)
            return partly(notTavern(path, "replaced while it was checked"));
        if (::unlinkat(one.directory->get(), one.place.name.constData(), 0) == 0) {
            removed = true;
            gone.append(path);
        } else if (errno != ENOENT) {
            return partly(makeFailure(GameError::FileError, path + QLatin1StringView(": cannot remove: ") + errnoText(errno)
                                                                + QLatin1StringView("; nothing was removed")));
        }
    }
    // The link stays: it leads nowhere now, which reads as no token.
    return removed;
}

bool tokenFilePresent(const QString &gameDirectory)
{
    return tokenStored(gameDirectory);
}

} // namespace tavern::game
