// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The way back from the system browser over D-Bus (task 65), so the login
// address never sits in Tavern's own process arguments.
//
// Written from the Desktop Entry Specification, "D-Bus Activation" and the
// DBusActivatable key
// (https://specifications.freedesktop.org/desktop-entry-spec/latest/dbus.html,
// .../recognized-keys.html): a desktop entry with DBusActivatable=true is
// started by sending the org.freedesktop.Application interface's
// Open(as uris, a{sv} platform_data) to the D-Bus name that is its desktop
// file ID without ".desktop", at the object path made from that name ("."
// becomes "/", "-" becomes "_"); the bus starts the program named by the
// D-Bus service file of that name when nobody owns it; the Exec key stays
// for launchers that do not do this. The service file format is the D-Bus
// specification's "Message Bus Starting Services (Activation)"
// (https://dbus.freedesktop.org/doc/dbus-specification.html#message-bus-starting-services).
//
// The path of an address:
//
//   browser -> its launcher (GIO's GDesktopAppInfo for one that honours
//   DBusActivatable) -> Open(["blizzard-hearthstone://...?ST=..."], {}) on
//   the session bus -> the bus starts `tavern login --dbus-activated`
//   (local.tavern.Login.service) if no one serves the name -> that process
//   checks the address and hands it to the waiting window over the
//   callback socket (callbackchannel.h) -> the window takes the token out
//   exactly as for `tavern login --callback`.
//
// What is checked, in this order, before anything leaves this process:
//  - the caller runs as this user: the bus says which uid sent the call
//    (org.freedesktop.DBus.GetConnectionUnixUser). The session bus is meant
//    to be one per user and machine (dbus-daemon(1), "auth"; its
//    session.conf authenticates by EXTERNAL, the peer's uid), but this
//    check does not rely on how a given bus is configured;
//  - exactly one address, in a login callback scheme (loginpolicy.h
//    isCallbackScheme), no longer than any callback src/game accepts;
//  - the socket's directory, the socket and the listening window are this
//    user's own (deliverCallback, DRAFT-48), and the window takes the
//    address only while it waits for the browser, and only when
//    tokenFromCallback accepts its shape (logincontroller.h).
// Anything else is dropped: the caller gets a D-Bus error with a plain
// sentence, and the log says why in fixed words, never any part of the
// address.
//
// What this does not hide (said plainly, task 65):
//  - Tavern's own arguments are "tavern login --dbus-activated", always;
//    the address is in a D-Bus message and in this process's memory, where
//    the copies this code holds are wiped after use. Copies inside libdbus
//    and the bus daemon are freed without being wiped.
//  - The launcher between the browser and the bus is not Tavern's. A
//    browser that runs `xdg-open URI` has the address in xdg-open's
//    arguments and in those of what xdg-open runs (`gio open URI`, or the
//    desktop's own opener), for as long as they live; D-Bus only takes it
//    out of Tavern's. A browser that hands the address to GIO inside its own
//    process has no such step. Which browser does which was not observed
//    here (no browser was opened). What was observed, with a private bus and
//    a throwaway data directory (tests/login gioOpensTheEntryByDBus): `gio
//    open URI` sent Open to the bus without running Exec, and the activated
//    process's arguments held no address. dbus-daemon logs the first 50
//    bytes of the requesting process's command line when it activates a
//    service ("comm=..."); for `/usr/bin/gio open <address>` that reaches
//    "blizzard-hearthstone://localhost", not the query that holds the
//    token.
//  - A launcher that ignores DBusActivatable runs the Exec line,
//    `tavern login --callback %u`, which is the fallback with the address
//    in the arguments for the moment before main() wipes it
//    (callbackchannel.h).

#include "callbackchannel.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QtDBus/QDBusContext>

namespace tavern::login {

// The D-Bus errors a dropped address gets (their messages are plain
// sentences without any part of the address).
inline constexpr char errorNotWaiting[] = "local.tavern.Login.Error.NotWaiting";
inline constexpr char errorNotALogin[] = "local.tavern.Login.Error.NotALogin";
inline constexpr char errorNotThisUser[] = "local.tavern.Login.Error.NotThisUser";
inline constexpr char errorNotPrivate[] = "local.tavern.Login.Error.NotPrivate";
inline constexpr char errorFailed[] = "local.tavern.Login.Error.Failed";

struct ActivationOptions {
    // Where the waiting window listens (callbackchannel.h).
    QString socketPath;
    // The process ends this long after its last call, and at the latest
    // after `lifetimeMs`.
    int idleMs = 5000;
    int lifetimeMs = 120000;
};

// The object at loginObjectPath: org.freedesktop.Application.
class LoginApplication : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Application")

public:
    explicit LoginApplication(ActivationOptions options, QObject *parent = nullptr);

signals:
    // A call came (any method): the idle timer starts again.
    void called();

public slots:
    // Starting the entry without an address: nothing to do (the entry is
    // hidden; the window is `tavern`).
    void Activate(const QVariantMap &platformData);
    void Open(const QStringList &uris, const QVariantMap &platformData);
    // The entry has no actions.
    void ActivateAction(const QString &actionName, const QVariantList &parameter, const QVariantMap &platformData);

private:
    bool callerIsThisUser();
    void drop(const char *error, const QString &sentence, const char *why);

    ActivationOptions m_options;
};

// `tavern login --dbus-activated`: what local.tavern.Login.service runs.
// Needs a QCoreApplication. Connects to the bus that started it (the
// DBUS_STARTER_ADDRESS the bus sets) or the session bus, serves the object,
// takes the name and runs the event loop until it has been idle for
// idleMs, the bus goes away, or lifetimeMs passed. Exit status 0, or 1 when
// there is no bus or the name is taken (`message` says why).
int runActivatedService(const ActivationOptions &options, QString *message = nullptr);

} // namespace tavern::login
