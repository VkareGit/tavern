// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The way back from the system browser, when the login was finished there.
//
// Written from a login through the real form, recorded in Tavern's web
// view (the address and the names of the fields it carried, never their
// values; the callback address
// blizzard-hearthstone://localhost:0/?ST=...),
// the Desktop Entry Specification for Exec and %u
// (https://specifications.freedesktop.org/desktop-entry-spec/latest/) and
// the x-scheme-handler/<scheme> convention of the shared MIME-info and MIME
// applications specifications
// (https://specifications.freedesktop.org/mime-apps-spec/latest/); the
// socket hand-over is the project's own design.
//
// The fallback opens the same login address in the user's browser. When the
// login ends, the browser hands blizzard-hearthstone://localhost:0/?ST=...
// to the desktop's handler for x-scheme-handler/blizzard-hearthstone, which
// is Tavern's desktop entry (src/login/local.tavern.Login.desktop). A
// launcher that honours its DBusActivatable=true sends the address in a
// D-Bus message to `tavern login --dbus-activated` (dbusactivation.h, task
// 65); any other runs its Exec line, the way described here:
//
//   Exec=tavern login --callback %u
//
// Either short-lived process (the CLI command) does not write the token
// itself. It hands the address to the Tavern window that started the login,
// over a local socket in $XDG_RUNTIME_DIR (a 0700 directory of the user),
// and the window takes the token out with src/game and saves it, exactly as
// for a login in its own view. Why:
//  - A callback is accepted only while a window is waiting for one. A web
//    page that sends the browser to blizzard-hearthstone://...?ST=<some
//    other account's token> cannot log Tavern into that account unless the
//    user has just started a login from Tavern.
//  - The address spends as little time as possible in a process's
//    arguments: the desktop entry has to pass it as an argument (%u), so the
//    command takes it out of argv and overwrites it with zeros as the first
//    thing in main(), before Qt copies the arguments (extractCallbackArgument
//    below). /proc/<pid>/cmdline then shows an empty argument. What cannot
//    be avoided: the browser's own launcher (xdg-open and what it runs) has
//    the address in its arguments for the moment it takes to start Tavern,
//    and the dynamic loader runs before main().
//  - The window checks that the process on the other end of the socket runs
//    as the same user (SO_PEERCRED), and so does the command before it sends
//    a byte of the address: the socket's directory must be this
//    user's own, a real directory nobody else may read or enter, the socket
//    this user's, and the listening process this user's. A session whose
//    XDG_RUNTIME_DIR points at a shared directory by mistake then refuses to
//    hand the login over instead of giving it to whoever listens there; the
//    window refuses to listen in such a directory too.
//
// Nothing here starts a process or touches the web engine, so the CLI links
// this library without Qt WebEngine.

#include "secret.h"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <functional>
#include <span>

#include <sys/types.h>

class QLocalServer;
class QSocketNotifier;
class QLocalSocket;

namespace tavern::login {

// The login's desktop entry: its desktop file ID is the D-Bus
// well-known name with ".desktop", as DBusActivatable requires
// (dbusactivation.h), in reverse-DNS form. "local" is the top-level domain
// RFC 6762 reserves (https://www.rfc-editor.org/rfc/rfc6762#section-3), no
// one's public domain, so the name claims no domain of anyone else.
inline constexpr char loginServiceName[] = "local.tavern.Login";
inline constexpr char loginDesktopId[] = "local.tavern.Login.desktop";
inline constexpr char loginObjectPath[] = "/local/tavern/Login";
inline constexpr char applicationInterface[] = "org.freedesktop.Application";
// The entry's ID before D-Bus activation, which a person's mimeapps.list may still
// name after an upgrade (README, "Logging in").
inline constexpr char earlierLoginDesktopId[] = "tavern-login.desktop";

// $XDG_RUNTIME_DIR/tavern-login-callback, or empty when the session has no
// runtime directory (then the fallback cannot wait for the browser).
QString callbackSocketPath();

// The value of --callback in a command line, taken out of argv.
class CallbackArgument {
public:
    // Looks for "--callback VALUE" or "--callback=VALUE" anywhere in argv,
    // copies VALUE into a wiped-on-destruction buffer and overwrites the
    // original bytes in argv with zeros, so the process's command line no
    // longer shows it. Call it first in main(), before QCoreApplication
    // copies the arguments; the command-line parser then sees an empty value.
    static CallbackArgument extract(int argc, char **argv);

    bool present() const noexcept { return m_present; }
    // Longer than the largest callback src/game accepts: refused unread.
    bool tooLarge() const noexcept { return m_tooLarge; }
    std::span<const unsigned char> bytes() const noexcept { return m_value.bytes(); }

private:
    bool m_present = false;
    bool m_tooLarge = false;
    game::SecretBytes m_value;
};

// What the waiting window answered.
struct Delivery {
    enum class Status {
        // The window took the address; `state` says how its login ended
        // ("logged-in" or "failed", with `reason`).
        Answered,
        // No window is waiting for a login (nothing listens on the socket).
        NotWaiting,
        // The socket or the answer broke.
        Failed,
        // The socket's directory, the socket or the listening process is
        // not this user's own (checkCallbackPlace, checkCallbackPeer):
        // nothing was sent.
        Refused,
    };
    Status status = Status::Failed;
    QString state;
    QString reason;
    QString detail;
};

Delivery deliverCallback(std::span<const unsigned char> encodedUrl, const QString &socketPath, int timeoutMs = 10000);

// Why the socket at `socketPath` may not carry a login (empty: it may):
// its directory is not a real directory of this user that only this user
// may read or enter, or (when `socketMustExist`) the socket is not a socket
// of this user.
QString checkCallbackPlace(const QString &socketPath, bool socketMustExist);

// Why the process on the other end of the connected local socket
// `descriptor` may not get a login (empty: it may): it does not run as
// `expectedUid`, or the kernel does not say who it is (SO_PEERCRED).
QString checkCallbackPeer(qintptr descriptor, uid_t expectedUid);

// `tavern login --callback URI`, for the command line: delivers the address
// and says what happened in an English sentence and a JSON object for
// --json. Exit code 0 only when the window saved a token.
struct CallbackCommandResult {
    int exitCode = 1;
    QString sentence;
    QJsonObject json;
};

CallbackCommandResult runCallbackCommand(const CallbackArgument &argument, const QString &socketPath = callbackSocketPath());

// The window's side: listens on the socket while a login waits for the
// browser.
class CallbackListener : public QObject {
    Q_OBJECT

public:
    // Gets the address (as encoded bytes; the listener wipes them after the
    // call) and returns the answer for the command: {"state": "logged-in"}
    // or {"state": "failed", "reason": ..., "detail": ...}.
    using Handler = std::function<QJsonObject(QByteArray &encodedUrl)>;

    explicit CallbackListener(Handler handler, QObject *parent = nullptr);
    ~CallbackListener() override;

    // Starts listening on `path`. Fails when another window owns the name
    // or another process listens there (another Tavern window waits for its
    // own login), or the socket cannot be made. The name is owned through an exclusive flock(2) on "<path>.lock" (0600, in the
    // same private directory, removed again by close()), held while
    // listening; under it the socket is
    // bound without removing anything first, and a socket file in the way is
    // removed only when nothing listens on it (one a crashed Tavern left).
    // A new lock file holds a small record from the moment
    // it has its name; a file at that name holding anything else is not
    // Tavern's and is left as it is (listen fails), and close() removes the
    // name only while it is still the file this listener locked.
    bool listen(const QString &path, QString *error);
    // Stops listening; removes the socket file only if it is still the one
    // this listener bound (the same device and inode).
    void close();
    bool isListening() const;

private:
    void accept();

    Handler m_handler;
    int m_listenFd = -1;
    int m_lockFd = -1;
    QSocketNotifier *m_notifier = nullptr;
    QString m_path;
    dev_t m_socketDevice = 0;
    ino_t m_socketInode = 0;
};

// The first line a client sends; anything else is dropped unread.
inline constexpr const char *callbackProtocolHeader = "TAVERN-LOGIN-CALLBACK/1";

} // namespace tavern::login
