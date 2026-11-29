// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where the login token of a game directory is kept, so that an install, an
// update, a resume or a recovery can never bring back a token the user
// logged out of nor lose a newer login (task 67, review drafts 37 and 43).
// Written from card doc-7 ("Karta: logowanie Battle.net i token"), fact 3
// (the game reads <game dir>/token relative to its working directory, which
// is the game directory: card doc-8 F1), and from the installer's
// transaction (src/install/installer.h), which builds a new tree beside the
// game directory and swaps the two with one rename.
//
// Why the token cannot be a plain file inside the game directory: the
// installer carries the user's files into the new tree before the swap, so
// a token file in the tree is copied (hard-linked) into it; a logout in the
// meantime removes only the live tree's name and the swap brings the old
// token back, and a login in the meantime writes a new file into the old
// tree, which the swap throws away. Measured in the review (doc-11 W4) and
// in tests/install's tokenChangesDuringAnUpdateAreKept.
//
// The rule: the token's bytes live outside every tree that is swapped,
//
//   <parent>/.<name>.tavern-token     the encrypted token, 0600, replaced
//                                     atomically (atomicfile.h)
//   <game>/token                      a relative symbolic link
//                                     "../.<name>.tavern-token"
//
// The installer puts the same link into every tree it builds, so both sides
// of a swap point at the one file; login replaces that file, logout deletes
// it, and neither touches the trees. The game's CoreFoundation stand-in
// opens "token" in its working directory and follows the link (stubs/,
// cf_read_token: open(2) without O_NOFOLLOW); a missing file reads as no
// token. The link is relative, so a copy of the game directory made
// elsewhere (a self-test sandbox, a backup) does not reach the token.
//
// Legacy: a regular <game>/token (written before this rule) is what the
// game reads until it is adopted: adoptLegacyToken moves it to the token
// file and puts the link in its place; the installer does that, under the
// game directory's lock, before it builds a tree, and login does it when it
// writes.
//
// The seam with the login code (src/login, src/game/tokenfile.h, the
// window): it writes with storeToken(), removes with forgetToken() and asks
// tokenStored(); none of them creates the game directory, so a login during
// a first install leaves the directory to the installer (draft 43).
//
// Header only, so it needs no entry in the build lists.

#include "atomicfile.h"
#include "gameresult.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <cerrno>
#include <cstring>
#include <span>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tavern::game {

inline constexpr char tokenLinkName[] = "token";

namespace tokenplace_detail {

inline QString cleanAbsolute(const QString &path)
{
    return QDir::cleanPath(QDir(path).absolutePath());
}

inline QString errnoText(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

// A token's file: regular, a non-zero multiple of the AES block.
inline bool looksLikeToken(const struct stat &status)
{
    return S_ISREG(status.st_mode) && status.st_size > 0 && status.st_size % 16 == 0;
}

} // namespace tokenplace_detail

// <parent>/.<name>.tavern-token for the game directory `gameDirectory`.
inline QString tokenStorePath(const QString &gameDirectory)
{
    const QFileInfo game(tokenplace_detail::cleanAbsolute(gameDirectory));
    return game.absolutePath() + QLatin1String("/.") + game.fileName() + QLatin1String(".tavern-token");
}

// The text of the link at <game>/token.
inline QByteArray tokenLinkText(const QString &gameDirectory)
{
    const QFileInfo game(tokenplace_detail::cleanAbsolute(gameDirectory));
    return QByteArray("../.") + QFile::encodeName(game.fileName()) + ".tavern-token";
}

// Makes `directory`/token the link for the game directory `gameDirectory`
// (`directory` is the game directory itself, or a tree that will become
// it). Replaces a link that is there; a regular file there must have been
// adopted first, anything else is left alone (NotTavern).
inline GameStatus placeTokenLink(const QString &directory, const QString &gameDirectory)
{
    const QByteArray path = QFile::encodeName(tokenplace_detail::cleanAbsolute(directory) + u'/' + QLatin1String(tokenLinkName));
    const QByteArray text = tokenLinkText(gameDirectory);
    struct stat status{};
    if (::lstat(path.constData(), &status) == 0) {
        if (S_ISLNK(status.st_mode)) {
            QByteArray current(4096, Qt::Uninitialized);
            const ssize_t length = ::readlink(path.constData(), current.data(), std::size_t(current.size()));
            if (length >= 0 && QByteArrayView(current.constData(), length) == QByteArrayView(text))
                return {};
        } else {
            return makeFailure(GameError::NotTavern, QFile::decodeName(path) + QLatin1String(" is not the token link; it is left as it is"));
        }
    }
    // A new link under a temporary name, renamed over the old one.
    const QByteArray part = path + ".tavern-part";
    ::unlink(part.constData());
    if (::symlink(text.constData(), part.constData()) != 0)
        return makeFailure(GameError::FileError, QFile::decodeName(part) + QLatin1String(": cannot make the link: ") + tokenplace_detail::errnoText(errno));
    if (::rename(part.constData(), path.constData()) != 0) {
        const int error = errno;
        ::unlink(part.constData());
        return makeFailure(GameError::FileError, QFile::decodeName(path) + QLatin1String(": cannot place the link: ") + tokenplace_detail::errnoText(error));
    }
    return {};
}

// Moves a regular <game>/token (the rule before this one) to the token file,
// replacing what is there (the game read the regular file, so it is the
// current login), and puts the link in its place. Nothing to do without one.
inline GameStatus adoptLegacyToken(const QString &gameDirectory)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    const QByteArray legacy = QFile::encodeName(game + u'/' + QLatin1String(tokenLinkName));
    struct stat status{};
    if (::lstat(legacy.constData(), &status) != 0 || !S_ISREG(status.st_mode))
        return {};
    if (::rename(legacy.constData(), QFile::encodeName(tokenStorePath(game)).constData()) != 0)
        return makeFailure(GameError::FileError, QFile::decodeName(legacy) + QLatin1String(": cannot move the token beside the game directory: ")
                                                     + tokenplace_detail::errnoText(errno));
    return placeTokenLink(game, game);
}

// Login: writes the encrypted token to the token file (0600, atomically),
// then, when the game directory exists, makes its "token" the link (a
// legacy regular file there is replaced). Never creates the game directory.
inline GameStatus storeToken(const QString &gameDirectory, std::span<const unsigned char> encrypted)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    if (const GameStatus written = writeFileAtomically(tokenStorePath(game), encrypted, 0600); !written)
        return written;
    struct stat status{};
    if (::lstat(QFile::encodeName(game).constData(), &status) != 0 || !S_ISDIR(status.st_mode))
        return {};
    const QByteArray legacy = QFile::encodeName(game + u'/' + QLatin1String(tokenLinkName));
    if (::lstat(legacy.constData(), &status) == 0 && S_ISREG(status.st_mode) && ::unlink(legacy.constData()) != 0)
        return makeFailure(GameError::FileError, QFile::decodeName(legacy) + QLatin1String(": cannot remove the old token file: ")
                                                     + tokenplace_detail::errnoText(errno));
    return placeTokenLink(game, game);
}

// Logout: deletes the token file and a legacy regular <game>/token. The
// link stays (it then leads nowhere, which reads as no token). Succeeds when
// there is nothing to delete. A file there that is not a token is left
// alone (NotTavern).
inline GameStatus forgetToken(const QString &gameDirectory)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    for (const QString &path : {tokenStorePath(game), game + u'/' + QLatin1String(tokenLinkName)}) {
        const QByteArray native = QFile::encodeName(path);
        struct stat status{};
        if (::lstat(native.constData(), &status) != 0 || S_ISLNK(status.st_mode))
            continue;
        if (!tokenplace_detail::looksLikeToken(status))
            return makeFailure(GameError::NotTavern, path + QLatin1String(" is not a token Tavern wrote; it is left as it is"));
        if (::unlink(native.constData()) != 0 && errno != ENOENT)
            return makeFailure(GameError::FileError, path + QLatin1String(": cannot remove: ") + tokenplace_detail::errnoText(errno));
    }
    return {};
}

// Whether a token is stored for the game directory: the token file, or a
// legacy regular <game>/token, is a regular file of a non-zero multiple of
// 16 bytes. From lstat alone; nothing is opened or read.
inline bool tokenStored(const QString &gameDirectory)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    struct stat status{};
    if (::lstat(QFile::encodeName(tokenStorePath(game)).constData(), &status) == 0 && tokenplace_detail::looksLikeToken(status))
        return true;
    return ::lstat(QFile::encodeName(game + u'/' + QLatin1String(tokenLinkName)).constData(), &status) == 0
           && tokenplace_detail::looksLikeToken(status);
}

} // namespace tavern::game
