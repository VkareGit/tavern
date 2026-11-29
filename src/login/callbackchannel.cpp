// SPDX-License-Identifier: GPL-3.0-or-later
#include "callbackchannel.h"

#include "logincallback.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QTimer>

#include <cerrno>
#include <cstring>
#include <memory>
#include <string>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcLoginChannel, "tavern.login.channel")

namespace tavern::login {

namespace {

constexpr qsizetype headerLength = static_cast<qsizetype>(std::char_traits<char>::length(callbackProtocolHeader));
constexpr qsizetype maxRequest = headerLength + 1 + game::maxCallbackLength + 1;
constexpr qsizetype maxReply = 4096;
constexpr int readTimeoutMs = 5000;

void wipeArray(QByteArray &bytes)
{
    if (!bytes.isEmpty()) {
        // data() detaches, so the wipe reaches this copy and no other.
        game::wipe(bytes.data(), static_cast<std::size_t>(bytes.size()));
    }
    bytes.clear();
}

// The value of --callback in argv[i] ("--callback=VALUE") or argv[i + 1].
char *callbackValue(int argc, char **argv, int i)
{
    static constexpr char flag[] = "--callback";
    const std::size_t flagLength = sizeof flag - 1;
    if (std::strncmp(argv[i], flag, flagLength) != 0)
        return nullptr;
    if (argv[i][flagLength] == '=')
        return argv[i] + flagLength + 1;
    if (argv[i][flagLength] == '\0' && i + 1 < argc)
        return argv[i + 1];
    return nullptr;
}

} // namespace

QString callbackSocketPath()
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtime.isEmpty() || !QDir::isAbsolutePath(runtime) || !QFileInfo(runtime).isDir())
        return {};
    return QDir::cleanPath(runtime) + QStringLiteral("/tavern-login-callback");
}

CallbackArgument CallbackArgument::extract(int argc, char **argv)
{
    CallbackArgument argument;
    for (int i = 1; i < argc; ++i) {
        char *value = callbackValue(argc, argv, i);
        if (!value)
            continue;
        const std::size_t length = std::strlen(value);
        argument.m_present = true;
        if (length > static_cast<std::size_t>(game::maxCallbackLength)) {
            argument.m_tooLarge = true;
        } else {
            argument.m_value = game::SecretBytes(length);
            argument.m_value.append(std::span(reinterpret_cast<const unsigned char *>(value), length));
        }
        game::wipe(value, length);
        break;
    }
    return argument;
}

QString checkCallbackPlace(const QString &socketPath, bool socketMustExist)
{
    const QString directory = QFileInfo(socketPath).absolutePath();
    struct stat info {};
    // lstat: a symlink in a shared place could be pointed elsewhere later.
    if (::lstat(QFile::encodeName(directory).constData(), &info) != 0)
        return QStringLiteral("%1 cannot be read: %2").arg(directory, QString::fromLocal8Bit(std::strerror(errno)));
    if (!S_ISDIR(info.st_mode))
        return QStringLiteral("%1 is not a directory").arg(directory);
    if (info.st_uid != ::getuid())
        return QStringLiteral("%1 belongs to another user").arg(directory);
    if ((info.st_mode & (S_IRWXG | S_IRWXO)) != 0)
        return QStringLiteral("other users may use %1 (mode %2)").arg(directory).arg(info.st_mode & 07777, 4, 8, QLatin1Char('0'));
    if (!socketMustExist)
        return {};
    struct stat socket {};
    if (::lstat(QFile::encodeName(socketPath).constData(), &socket) != 0)
        return {};  // Nothing listens: the connection says so.
    if (!S_ISSOCK(socket.st_mode))
        return QStringLiteral("%1 is not a socket").arg(socketPath);
    if (socket.st_uid != ::getuid())
        return QStringLiteral("%1 belongs to another user").arg(socketPath);
    return {};
}

QString checkCallbackPeer(qintptr descriptor, uid_t expectedUid)
{
    struct ucred peer {};
    socklen_t length = sizeof peer;
    if (::getsockopt(static_cast<int>(descriptor), SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || length != sizeof peer)
        return QStringLiteral("the system does not say which user the other end runs as");
    if (peer.uid != expectedUid)
        return QStringLiteral("the other end runs as another user (uid %1)").arg(peer.uid);
    return {};
}

Delivery deliverCallback(std::span<const unsigned char> encodedUrl, const QString &socketPath, int timeoutMs)
{
    Delivery delivery;
    if (socketPath.isEmpty()) {
        delivery.status = Delivery::Status::NotWaiting;
        delivery.detail = QStringLiteral("the session has no XDG_RUNTIME_DIR");
        return delivery;
    }
    // DRAFT-48: who receives the address is checked before any of it is
    // sent.
    if (const QString refused = checkCallbackPlace(socketPath, true); !refused.isEmpty()) {
        delivery.status = Delivery::Status::Refused;
        delivery.detail = refused;
        return delivery;
    }
    QLocalSocket socket;
    socket.connectToServer(socketPath);
    if (!socket.waitForConnected(timeoutMs)) {
        const auto error = socket.error();
        delivery.status = error == QLocalSocket::ServerNotFoundError || error == QLocalSocket::ConnectionRefusedError
                              ? Delivery::Status::NotWaiting
                              : Delivery::Status::Failed;
        delivery.detail = socket.errorString();
        return delivery;
    }
    if (const QString refused = checkCallbackPeer(socket.socketDescriptor(), ::getuid()); !refused.isEmpty()) {
        socket.abort();
        delivery.status = Delivery::Status::Refused;
        delivery.detail = refused;
        return delivery;
    }
    socket.write(callbackProtocolHeader);
    socket.write("\n", 1);
    socket.write(reinterpret_cast<const char *>(encodedUrl.data()), static_cast<qint64>(encodedUrl.size()));
    socket.write("\n", 1);
    if (!socket.waitForBytesWritten(timeoutMs) && socket.bytesToWrite() > 0) {
        delivery.detail = socket.errorString();
        return delivery;
    }
    QByteArray reply;
    while (!reply.contains('\n') && reply.size() < maxReply) {
        if (!socket.bytesAvailable() && !socket.waitForReadyRead(timeoutMs))
            break;
        reply += socket.read(maxReply - reply.size());
    }
    const qsizetype newline = reply.indexOf('\n');
    if (newline < 0) {
        delivery.detail = QStringLiteral("the Tavern window did not answer");
        return delivery;
    }
    const QJsonObject answer = QJsonDocument::fromJson(reply.first(newline)).object();
    delivery.state = answer.value(QStringLiteral("state")).toString();
    delivery.reason = answer.value(QStringLiteral("reason")).toString();
    delivery.detail = answer.value(QStringLiteral("detail")).toString();
    delivery.status = delivery.state.isEmpty() ? Delivery::Status::Failed : Delivery::Status::Answered;
    if (delivery.state.isEmpty())
        delivery.detail = QStringLiteral("the Tavern window sent an answer Tavern does not understand");
    socket.disconnectFromServer();
    return delivery;
}

CallbackCommandResult runCallbackCommand(const CallbackArgument &argument, const QString &socketPath)
{
    CallbackCommandResult result;
    QJsonObject json;
    json.insert(QStringLiteral("command"), QStringLiteral("login-callback"));
    if (!argument.present() || (argument.bytes().empty() && !argument.tooLarge())) {
        result.exitCode = 2;
        result.sentence = QStringLiteral("No callback address was given. Usage: tavern login --callback URI");
        json.insert(QStringLiteral("state"), QStringLiteral("failed"));
        json.insert(QStringLiteral("reason"), QStringLiteral("no-callback"));
    } else if (argument.tooLarge()) {
        result.sentence = QStringLiteral("The callback address is too long to be a Battle.net login; it was ignored.");
        json.insert(QStringLiteral("state"), QStringLiteral("failed"));
        json.insert(QStringLiteral("reason"), QStringLiteral("too-large"));
    } else {
        const Delivery delivery = deliverCallback(argument.bytes(), socketPath);
        switch (delivery.status) {
        case Delivery::Status::Answered:
            json.insert(QStringLiteral("state"), delivery.state);
            if (delivery.state == QLatin1String("logged-in")) {
                result.exitCode = 0;
                result.sentence = QStringLiteral("Logged in. Tavern saved the login for the game.");
            } else {
                json.insert(QStringLiteral("reason"), delivery.reason);
                result.sentence = QStringLiteral("The login did not complete (%1). See the Tavern window.")
                                      .arg(delivery.reason.isEmpty() ? delivery.state : delivery.reason);
            }
            break;
        case Delivery::Status::NotWaiting:
            json.insert(QStringLiteral("state"), QStringLiteral("failed"));
            json.insert(QStringLiteral("reason"), QStringLiteral("not-waiting"));
            result.sentence = QStringLiteral("No Tavern window is waiting for a login, so this one was ignored. "
                                             "Start the login in Tavern, then finish it in the browser.");
            break;
        case Delivery::Status::Failed:
            json.insert(QStringLiteral("state"), QStringLiteral("failed"));
            json.insert(QStringLiteral("reason"), QStringLiteral("channel-failed"));
            result.sentence = QStringLiteral("Could not hand the login to the Tavern window: %1.").arg(delivery.detail);
            break;
        case Delivery::Status::Refused:
            json.insert(QStringLiteral("state"), QStringLiteral("failed"));
            json.insert(QStringLiteral("reason"), QStringLiteral("channel-not-private"));
            result.sentence = QStringLiteral("The login was not handed over, because the place it would go is not "
                                             "private to you: %1. Check XDG_RUNTIME_DIR.")
                                  .arg(delivery.detail);
            break;
        }
        if (!delivery.detail.isEmpty())
            json.insert(QStringLiteral("detail"), delivery.detail);
    }
    json.insert(QStringLiteral("message"), result.sentence);
    result.json = json;
    return result;
}

CallbackListener::CallbackListener(Handler handler, QObject *parent) : QObject(parent), m_handler(std::move(handler)) {}

CallbackListener::~CallbackListener()
{
    close();
}

bool CallbackListener::isListening() const
{
    return m_server && m_server->isListening();
}

bool CallbackListener::listen(const QString &path, QString *error)
{
    close();
    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("the session has no XDG_RUNTIME_DIR");
        return false;
    }
    // Not in a directory others may use (DRAFT-48).
    if (const QString refused = checkCallbackPlace(path, false); !refused.isEmpty()) {
        if (error)
            *error = refused;
        return false;
    }
    // Another window waiting for its own login keeps its socket.
    {
        QLocalSocket probe;
        probe.connectToServer(path);
        if (probe.waitForConnected(300)) {
            probe.disconnectFromServer();
            if (error)
                *error = QStringLiteral("another Tavern window is already waiting for a login");
            return false;
        }
    }
    // A socket file left by a Tavern that crashed.
    QLocalServer::removeServer(path);
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    m_server->setMaxPendingConnections(4);
    if (!m_server->listen(path)) {
        if (error)
            *error = m_server->errorString();
        delete m_server;
        m_server = nullptr;
        return false;
    }
    connect(m_server, &QLocalServer::newConnection, this, &CallbackListener::accept);
    qCInfo(lcLoginChannel) << "waiting for the browser's callback on" << path;
    return true;
}

void CallbackListener::close()
{
    if (!m_server)
        return;
    const QString path = m_server->fullServerName();
    m_server->close();
    // Later, not now: close() is reached from inside a connection's
    // handler (a callback that ends the login stops the waiting), and the
    // connection must outlive its own handler to send the answer.
    m_server->deleteLater();
    m_server = nullptr;
    QLocalServer::removeServer(path);
}

void CallbackListener::accept()
{
    while (m_server && m_server->hasPendingConnections()) {
        QLocalSocket *socket = m_server->nextPendingConnection();
        // The connection belongs to the listener, not to the server, so
        // closing the server does not take an open connection with it.
        socket->setParent(this);
        // Only a process of this user may hand in a login.
        if (!checkCallbackPeer(socket->socketDescriptor(), ::getuid()).isEmpty()) {
            qCWarning(lcLoginChannel) << "refused a callback from another user";
            socket->abort();
            socket->deleteLater();
            continue;
        }
        auto buffer = std::make_shared<QByteArray>();
        auto *timeout = new QTimer(socket);
        timeout->setSingleShot(true);
        connect(timeout, &QTimer::timeout, socket, [socket, buffer] {
            wipeArray(*buffer);
            socket->abort();
        });
        timeout->start(readTimeoutMs);
        connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
            wipeArray(*buffer);
            socket->deleteLater();
        });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
            *buffer += socket->read(maxRequest - buffer->size());
            const qsizetype first = buffer->indexOf('\n');
            if (first >= 0 && buffer->first(first) != QByteArrayView(callbackProtocolHeader)) {
                wipeArray(*buffer);
                socket->abort();
                return;
            }
            const qsizetype second = first >= 0 ? buffer->indexOf('\n', first + 1) : -1;
            if (second < 0) {
                if (buffer->size() >= maxRequest) {
                    wipeArray(*buffer);
                    socket->abort();
                }
                return;
            }
            QByteArray url = buffer->sliced(first + 1, second - first - 1);
            wipeArray(*buffer);
            const QJsonObject answer = m_handler ? m_handler(url) : QJsonObject{{"state", "failed"}};
            wipeArray(url);
            socket->write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n');
            socket->disconnectFromServer();
        });
    }
}

} // namespace tavern::login
