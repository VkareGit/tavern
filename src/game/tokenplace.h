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
// game reads until it is adopted: adoptLegacyToken moves it beside the game
// directory and puts the link in its place; the installer does that, under
// the game directory's lock, before it builds a tree, and login does it when
// it writes.
//
// One order for the three writers (second review R5, R6, R19): login
// (storeToken), the installer's adoption (adoptLegacyToken) and logout
// (forgetToken, tokenfile.h removeTokenFile) each run under one lock, an
// exclusive flock(2) on the directory that holds the game directory and the
// token file (the one directory none of them replaces); a second Tavern
// waits for the first to finish. Before anything is changed, each one
// recognises what is there: a regular <game>/token is touched only when it
// decrypts for this user to a token (isTokenFileFor, the check logout makes),
// a link there only when it is the link above; anything else is left where
// it is and the call fails with NotTavern, saying so. An adopted token is
// written beside the game directory as a new 0600 file (writeFileAtomically)
// before its bytes are there, and never replaces a newer token file there:
// of the two, the one modified last is the login (a login interrupted
// between its file and its link leaves the older regular file behind).
//
// The seam with the login code (src/login, src/game/tokenfile.h, the
// window): it writes with storeToken(), removes with forgetToken() or
// removeTokenFile() and asks savedLogin(); none of them creates the game
// directory, so a login during a first install leaves the directory to the
// installer (draft 43). The launch check asks ensureTokenReachable(), which
// puts back a missing link (second review R13).

#include "atomicfile.h"
#include "gameresult.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringView>

#include <functional>
#include <span>

#include <sys/stat.h>

namespace tavern::game {

inline constexpr char tokenLinkName[] = "token";

namespace testing {
// For the tests only: called at named moments of the token's operations
// ("stored": login has written the token file and not yet placed the link;
// "checked": logout has checked what it will remove and not yet removed
// it), with the token lock held, so a test can run another operation there;
// and "locking", right before TokenLock::take waits for the lock.
inline std::function<void(QStringView)> tokenCheckpoint;
} // namespace testing

namespace tokenplace_detail {

inline QString cleanAbsolute(const QString &path)
{
    return QDir::cleanPath(QDir(path).absolutePath());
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

// The token lock of `gameDirectory` (see above), held while it lives. Taken
// by every function below that changes something; exposed for logout
// (tokenfile.cpp). NotFound when the directory that holds the game
// directory does not exist.
//
// Once it has the lock it proves the place (third review T13): the
// directory it locked must still be the one the path names, and must still
// hold the game directory when it held it before the wait. A folder move
// holds this lock on the old folder until the old contents are gone, so a
// login or logout that waited for it would otherwise act on the old place:
// it fails with Moved instead, having changed nothing, and the caller
// resolves the folder again.
class TokenLock {
public:
    static GameResult<TokenLock> take(const QString &gameDirectory);
    TokenLock(TokenLock &&other) noexcept;
    TokenLock &operator=(TokenLock &&) = delete;
    TokenLock(const TokenLock &) = delete;
    TokenLock &operator=(const TokenLock &) = delete;
    ~TokenLock();

private:
    explicit TokenLock(int fd) : m_fd(fd) {}
    int m_fd = -1;
};

// Makes `directory`/token the link for the game directory `gameDirectory`
// (`directory` is the game directory itself, or a tree that will become
// it). Replaces a link that is there; a regular file there must have been
// adopted first, anything else is left alone (NotTavern).
GameStatus placeTokenLink(const QString &directory, const QString &gameDirectory);

// Moves a regular <game>/token (the rule before this one) beside the game
// directory and puts the link in its place, when it is a token saved for
// `userName` (the installer's form takes this process's user,
// currentGameUser()). A newer token file beside the game directory is kept
// (see above). Nothing to do when <game>/token is absent or a link; a file
// there that is not this user's token, or a directory or other entry, is
// left where it is (NotTavern). So is everything when the name beside the
// game directory holds anything but a login of this user (third review
// T19): neither place is changed.
GameStatus adoptLegacyToken(const QString &gameDirectory);
GameStatus adoptLegacyToken(const QString &gameDirectory, QStringView userName);

// Login: writes the encrypted token to the token file (0600, atomically),
// then, when the game directory exists, makes its "token" the link (a
// regular token file of `userName` there is replaced by it, as is a link;
// anything else there is refused before anything is written, NotTavern).
// The token file it replaces must be a login of `userName` too (third
// review T19): anything else at that name is left alone, NotTavern.
// Never creates the game directory. The form without a user name takes
// this process's user.
GameStatus storeToken(const QString &gameDirectory, std::span<const unsigned char> encrypted);
GameStatus storeToken(const QString &gameDirectory, std::span<const unsigned char> encrypted, QStringView userName);

// Logout: deletes the token file and a legacy regular <game>/token of this
// process's user. The link stays (it then leads nowhere, which reads as no
// token). Succeeds when there is nothing to delete. A file there that is not
// a token, or a link there that is not Tavern's, is left alone (NotTavern).
GameStatus forgetToken(const QString &gameDirectory);

// Whether a token is stored for the game directory: the token file, or a
// legacy regular <game>/token, is a regular file of a non-zero multiple of
// 16 bytes. From lstat alone; nothing is opened or read. A cheap hint for
// the installer and the tests, not what to show a person: savedLogin()
// below decrypts.
inline bool tokenStored(const QString &gameDirectory)
{
    const QString game = tokenplace_detail::cleanAbsolute(gameDirectory);
    struct stat status{};
    if (::lstat(QFile::encodeName(tokenStorePath(game)).constData(), &status) == 0 && tokenplace_detail::looksLikeToken(status))
        return true;
    return ::lstat(QFile::encodeName(game + u'/' + QLatin1String(tokenLinkName)).constData(), &status) == 0
           && tokenplace_detail::looksLikeToken(status);
}

// What a person is told about their saved login (task 57, draft DRAFT-80):
// one answer for `tavern login --status`, the window's "logged in" and the
// login view, so none of them calls a file of a token's size a login.
// Unlike tokenStored(), each file is read and decrypted with the key of the
// user (in memory; the plain text is wiped by isTokenFileFor and never
// returned), with the recognition every writer above uses. Takes no lock
// and changes nothing.
enum class SavedLoginState : quint8 {
    // No login is saved for this game directory.
    None,
    // A login Tavern saved for this user: the file beside the game
    // directory, or a regular <game>/token of the earlier rule.
    Saved,
    // Something is there, but it is not a login the game would read for
    // this user; `reason` says what.
    Damaged,
};

struct SavedLogin {
    SavedLoginState state = SavedLoginState::None;
    // A fixed name, never anything read from a file:
    //  Saved:   "" or "link-missing" (the link <game>/token is gone; the
    //           launch check puts it back, ensureTokenReachable)
    //  Damaged: "unreadable"   (a file of a token's size that does not
    //                           decrypt for this user: saved for another
    //                           user name, or damaged)
    //           "cut-short"    (empty, or not a whole number of AES blocks)
    //           "other-owner"  (a file of another system user)
    //           "not-a-file"   (a directory, a link or another entry where
    //                           the token's file should be, or a file far
    //                           too large to be a login)
    //           "foreign-link" (<game>/token is a link Tavern did not make)
    //           "cannot-inspect" (the place cannot be looked at: permissions)
    QString reason;
    // The file the answer is about (a path; never its contents).
    QString path;
};

// The form without a user name takes this process's user (currentGameUser);
// when that cannot be found, the answer is Damaged, "cannot-inspect".
SavedLogin savedLogin(const QString &gameDirectory);
SavedLogin savedLogin(const QString &gameDirectory, QStringView userName);

// Whether the game, started in `gameDirectory`, reads the saved login
// (second review R13: saved and readable are two facts).
enum class TokenReach : quint8 {
    // No login is saved (or the game directory is not there).
    None,
    // <game>/token is Tavern's link and the token file is there, or it is a
    // regular token file of the earlier rule.
    Reachable,
    // A login was saved beside the game directory but the link was missing;
    // it has been put back.
    Repaired,
    // inspectTokenReach only: a login is saved beside the game directory
    // but the link is missing; nothing was put back.
    LinkMissing,
};

// The answer, putting back a missing link (Tavern's own; under the token
// lock). Something else at <game>/token (another link, a directory, a file
// that is not a login of this user) is not replaced: NotTavern, saying
// what is there. A file counts as a saved login only when it decrypts to a
// token for this process's user (second review R13), at either place.
GameResult<TokenReach> ensureTokenReachable(const QString &gameDirectory);

// The same answer for a check that changes nothing (third review T27:
// tavern verify --no-repair, tavern launch --check): no lock is taken and a
// missing link is reported as LinkMissing, not put back.
GameResult<TokenReach> inspectTokenReach(const QString &gameDirectory);

} // namespace tavern::game
