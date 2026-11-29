#pragma once

// The way back from the system browser (task 35, criterion 3).
//
// The fallback opens the same login address in the user's browser. When the
// login ends, the browser hands blizzard-hearthstone://localhost:0/?ST=...
// to the desktop's handler for x-scheme-handler/blizzard-hearthstone, which
// is Tavern's desktop entry (src/login/tavern-login.desktop):
//
//   Exec=tavern login --callback %u
//
// That short-lived process (the CLI command) does not write the token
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
//    as the same user (SO_PEERCRED).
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

class QLocalServer;
class QLocalSocket;

namespace tavern::login {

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
    };
    Status status = Status::Failed;
    QString state;
    QString reason;
    QString detail;
};

Delivery deliverCallback(std::span<const unsigned char> encodedUrl, const QString &socketPath, int timeoutMs = 10000);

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

    // Starts listening on `path`. Fails when another process already
    // listens there (another Tavern window waits for its own login) or the
    // socket cannot be made; a socket file left by a crashed Tavern is
    // replaced.
    bool listen(const QString &path, QString *error);
    void close();
    bool isListening() const;

private:
    void accept();

    Handler m_handler;
    QLocalServer *m_server = nullptr;
};

// The first line a client sends; anything else is dropped unread.
inline constexpr const char *callbackProtocolHeader = "TAVERN-LOGIN-CALLBACK/1";

} // namespace tavern::login
