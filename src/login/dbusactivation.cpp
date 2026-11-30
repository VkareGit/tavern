// SPDX-License-Identifier: GPL-3.0-or-later
// Written from the Desktop Entry Specification ("D-Bus Activation") and the
// D-Bus specification (activation, GetConnectionUnixUser); see
// dbusactivation.h.

#include "dbusactivation.h"

#include "callbackchannel.h"
#include "loginpolicy.h"
#include "logincallback.h"
#include "secret.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QTimer>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusConnectionInterface>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusReply>

#include <unistd.h>

Q_LOGGING_CATEGORY(lcLoginActivation, "tavern.login.dbus")

namespace tavern::login {

namespace {

// Overwrites the characters of `text` in place. Qt hands the call's
// arguments over in implicitly shared strings: writing through the shared
// buffer reaches every QString that refers to it (the message's copy too),
// which is the point. A null or empty string has no buffer of its own.
void wipeShared(const QString &text)
{
    if (text.isEmpty())
        return;
    game::wipe(const_cast<QChar *>(text.constData()), std::size_t(text.size()) * sizeof(QChar));
}

// The scheme of `uri`, the part before the first ':'.
QStringView schemeOf(const QString &uri)
{
    const qsizetype colon = uri.indexOf(u':');
    return colon > 0 ? QStringView(uri).first(colon) : QStringView();
}

} // namespace

LoginApplication::LoginApplication(ActivationOptions options, QObject *parent) : QObject(parent), m_options(std::move(options)) {}

bool LoginApplication::callerIsThisUser()
{
    const QDBusReply<uint> uid = connection().interface()->serviceUid(message().service());
    return uid.isValid() && uid.value() == ::getuid();
}

void LoginApplication::drop(const char *error, const QString &sentence, const char *why)
{
    qCInfo(lcLoginActivation) << "a login address from D-Bus was dropped:" << why;
    sendErrorReply(QString::fromLatin1(error), sentence);
}

void LoginApplication::Activate(const QVariantMap &platformData)
{
    Q_UNUSED(platformData);
    emit called();
}

void LoginApplication::ActivateAction(const QString &actionName, const QVariantList &parameter, const QVariantMap &platformData)
{
    Q_UNUSED(actionName);
    Q_UNUSED(parameter);
    Q_UNUSED(platformData);
    emit called();
    sendErrorReply(QDBusError::UnknownMethod, QStringLiteral("Tavern's login entry has no actions."));
}

void LoginApplication::Open(const QStringList &uris, const QVariantMap &platformData)
{
    Q_UNUSED(platformData);
    emit called();
    // Every copy of the addresses this process holds is wiped on the way out.
    struct Wipe {
        const QStringList &list;
        ~Wipe()
        {
            for (const QString &uri : list)
                wipeShared(uri);
        }
    } wipe{uris};
    if (!callerIsThisUser())
        return drop(errorNotThisUser, QStringLiteral("Tavern takes a login only from programs of the same user."), "the caller is not this user");
    if (uris.size() != 1)
        return drop(errorNotALogin, QStringLiteral("A Battle.net login comes back as exactly one address."), "not exactly one address");
    const QString &uri = uris.constFirst();
    if (!isCallbackScheme(schemeOf(uri)))
        return drop(errorNotALogin, QStringLiteral("This is not a Battle.net login address, so Tavern ignored it."), "not a login callback scheme");
    if (uri.size() > game::maxCallbackLength)
        return drop(errorNotALogin, QStringLiteral("The address is too long to be a Battle.net login, so Tavern ignored it."), "too long");
    QByteArray utf8 = uri.toUtf8();
    game::SecretBytes encoded(std::size_t(utf8.size()));
    encoded.append(std::span(reinterpret_cast<const unsigned char *>(utf8.constData()), std::size_t(utf8.size())));
    game::wipe(utf8.data(), std::size_t(utf8.size()));
    utf8.clear();
    if (encoded.size() > std::size_t(game::maxCallbackLength))
        return drop(errorNotALogin, QStringLiteral("The address is too long to be a Battle.net login, so Tavern ignored it."), "too long");

    const Delivery delivery = deliverCallback(encoded.bytes(), m_options.socketPath);
    switch (delivery.status) {
    case Delivery::Status::Answered:
        if (delivery.state == QLatin1String("logged-in")) {
            qCInfo(lcLoginActivation) << "a login from D-Bus was handed to the Tavern window, which saved it";
            return;
        }
        if (delivery.reason == QLatin1String("not-waiting"))
            return drop(errorNotWaiting, QStringLiteral("No Tavern window is waiting for a login, so this one was ignored."),
                        "the window is not waiting for one");
        qCInfo(lcLoginActivation).noquote() << "the Tavern window did not complete the login:" << delivery.reason;
        sendErrorReply(QString::fromLatin1(errorFailed),
                       QStringLiteral("The login did not complete (%1). See the Tavern window.").arg(delivery.reason));
        return;
    case Delivery::Status::NotWaiting:
        return drop(errorNotWaiting, QStringLiteral("No Tavern window is waiting for a login, so this one was ignored."),
                    "no window is waiting for one");
    case Delivery::Status::Refused:
        return drop(errorNotPrivate,
                    QStringLiteral("The login was not handed over, because the place it would go is not private to you. Check XDG_RUNTIME_DIR."),
                    "the callback socket is not private to this user");
    case Delivery::Status::Failed:
        break;
    }
    drop(errorFailed, QStringLiteral("Could not hand the login to the Tavern window."), "the callback socket failed");
}

int runActivatedService(const ActivationOptions &options, QString *message)
{
    const auto fail = [message](const QString &why) {
        if (message)
            *message = why;
        return 1;
    };
    // The bus that started this process; a launch by hand uses the session
    // bus.
    QDBusConnection bus = qEnvironmentVariableIsEmpty("DBUS_STARTER_ADDRESS")
                              ? QDBusConnection::sessionBus()
                              : QDBusConnection::connectToBus(QDBusConnection::ActivationBus, QStringLiteral("tavern-activation"));
    if (!bus.isConnected())
        return fail(QStringLiteral("there is no D-Bus session bus: %1").arg(bus.lastError().message()));

    LoginApplication application(options);
    if (!bus.registerObject(QString::fromLatin1(loginObjectPath), &application, QDBusConnection::ExportAllSlots))
        return fail(QStringLiteral("cannot serve %1 on the session bus").arg(QString::fromLatin1(loginObjectPath)));
    const QDBusReply<QDBusConnectionInterface::RegisterServiceReply> owned = bus.interface()->registerService(
        QString::fromLatin1(loginServiceName), QDBusConnectionInterface::DontQueueService, QDBusConnectionInterface::DontAllowReplacement);
    if (!owned.isValid() || owned.value() != QDBusConnectionInterface::ServiceRegistered)
        return fail(QStringLiteral("%1 is already served on the session bus").arg(QString::fromLatin1(loginServiceName)));

    QTimer idle;
    idle.setSingleShot(true);
    idle.setInterval(options.idleMs);
    QObject::connect(&idle, &QTimer::timeout, QCoreApplication::instance(), &QCoreApplication::quit);
    QObject::connect(&application, &LoginApplication::called, &idle, qOverload<>(&QTimer::start));
    idle.start();
    QTimer::singleShot(options.lifetimeMs, QCoreApplication::instance(), &QCoreApplication::quit);
    // The bus going away (its daemon stopped, the session ended).
    bus.connect(QString(), QStringLiteral("/org/freedesktop/DBus/Local"), QStringLiteral("org.freedesktop.DBus.Local"),
                QStringLiteral("Disconnected"), QCoreApplication::instance(), SLOT(quit()));
    qCInfo(lcLoginActivation) << "serving" << loginServiceName << "for a login from the browser";
    const int status = QCoreApplication::exec();
    bus.unregisterService(QString::fromLatin1(loginServiceName));
    bus.unregisterObject(QString::fromLatin1(loginObjectPath));
    return status;
}

} // namespace tavern::login
