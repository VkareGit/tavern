// SPDX-License-Identifier: GPL-3.0-or-later
#include "callbackchannel.h"

#include "logincallback.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/types.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcLoginChannel, "tavern.login.channel")

namespace tavern::login {

namespace testing {
// For the tests only (tests/login declares it): called at a named moment of
// listen(), so a test can start a second window's listen there.
std::function<void(QStringView)> listenerCheckpoint;
} // namespace testing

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
    return m_listenFd >= 0;
}

namespace {

// A new listening socket bound at `path` (never replacing what is there:
// bind(2) fails with EADDRINUSE then); -1 with errno set.
int bindListener(const QByteArray &path)
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (std::size_t(path.size()) >= sizeof address.sun_path) {
        ::close(fd);
        errno = ENAMETOOLONG;
        return -1;
    }
    std::memcpy(address.sun_path, path.constData(), std::size_t(path.size()));
    if (::bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0 || ::listen(fd, 4) != 0) {
        const int error = errno;
        ::close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

// Whether a process accepts connections on the socket at `path` now.
bool someoneListens(const QByteArray &path)
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return true; // cannot tell: assume it is taken
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.constData(), std::min(std::size_t(path.size()), sizeof address.sun_path - 1));
    const bool connected = ::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0;
    const int error = errno;
    ::close(fd);
    // ECONNREFUSED: a socket file nobody listens on; ENOENT: gone.
    return connected || (error != ECONNREFUSED && error != ENOENT);
}

// The lock file's record (third review T20): written into every lock this
// listener makes, before the file has its name, so an existing file is
// this Tavern's only when it holds it (or nothing at all: the lock files of
// earlier Tavern windows were empty, and an empty file holds nothing to
// lose).
QByteArray lockRecord()
{
    return QByteArrayLiteral("{\"kind\":\"tavern-login-lock\",\"pid\":") + QByteArray::number(qint64(::getpid())) + "}\n";
}

bool isLockRecord(const QByteArray &bytes)
{
    if (bytes.isEmpty())
        return true;
    const QJsonObject root = QJsonDocument::fromJson(bytes).object();
    return root.value(QLatin1String("kind")).toString() == QLatin1String("tavern-login-lock") && root.value(QLatin1String("pid")).toInteger() > 0;
}

QByteArray readLock(int fd)
{
    QByteArray bytes(4097, Qt::Uninitialized);
    const ssize_t got = ::pread(fd, bytes.data(), std::size_t(bytes.size()), 0);
    bytes.truncate(got > 0 ? got : 0);
    return bytes;
}

// A new lock named `name` in `directory`, born with its record and locked:
// an unnamed file (O_TMPFILE) linked to the name only when it is free, else
// the name made with O_EXCL and written at once. -1 with EEXIST when a file
// has the name now.
int createLock(int directory, const QByteArray &name)
{
    const QByteArray record = lockRecord();
    int fd = ::openat(directory, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0) {
        const QByteArray self = "/proc/self/fd/" + QByteArray::number(fd);
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::pwrite(fd, record.constData(), std::size_t(record.size()), 0) == record.size()
            && ::linkat(AT_FDCWD, self.constData(), directory, name.constData(), AT_SYMLINK_FOLLOW) == 0)
            return fd;
        const int error = errno;
        ::close(fd);
        if (error == EEXIST || ::access("/proc/self/fd", F_OK) == 0) {
            errno = error;
            return -1;
        }
    } else if (errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL) {
        return -1;
    }
    fd = ::openat(directory, name.constData(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return -1;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0 || ::pwrite(fd, record.constData(), std::size_t(record.size()), 0) != record.size()) {
        const int error = errno;
        ::unlinkat(directory, name.constData(), 0);
        ::close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

} // namespace

bool CallbackListener::listen(const QString &path, QString *error)
{
    close();
    auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (path.isEmpty())
        return fail(QStringLiteral("the session has no XDG_RUNTIME_DIR"));
    // Not in a directory others may use (DRAFT-48).
    if (const QString refused = checkCallbackPlace(path, false); !refused.isEmpty())
        return fail(refused);
    const QByteArray native = QFile::encodeName(path);
    // Who owns the name: the window that holds this lock. Another window
    // waiting for its own login keeps it, and its socket.
    const QByteArray lockPath = native + ".lock";
    const QByteArray lockName = QFile::encodeName(QFileInfo(path).fileName()) + ".lock";
    const int directory = ::open(QFile::encodeName(QFileInfo(path).absolutePath()).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0)
        return fail(QStringLiteral("cannot open %1: %2").arg(QFileInfo(path).absolutePath(), QString::fromLocal8Bit(std::strerror(errno))));
    int lock = -1;
    for (int attempt = 0; attempt < 8 && lock < 0; ++attempt) {
        bool fresh = false;
        int fd = ::openat(directory, lockName.constData(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0 && errno == ENOENT) {
            fd = createLock(directory, lockName);
            if (fd < 0 && (errno == EEXIST || errno == ENOENT))
                continue;
            fresh = fd >= 0;
        }
        if (fd < 0) {
            const int why = errno;
            ::close(directory);
            return fail(QStringLiteral("cannot open %1: %2").arg(QFile::decodeName(lockPath), QString::fromLocal8Bit(std::strerror(why))));
        }
        struct stat held{};
        if (::fstat(fd, &held) != 0 || !S_ISREG(held.st_mode) || held.st_uid != ::getuid()) {
            ::close(fd);
            ::close(directory);
            return fail(QStringLiteral("%1 is not a lock file of this user").arg(QFile::decodeName(lockPath)));
        }
        if (!fresh && ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            ::close(directory);
            return fail(QStringLiteral("another Tavern window is already waiting for a login"));
        }
        // Still the file at the name? A window that closed removed it
        // (close() below) after this one opened it: open it again.
        struct stat named{};
        if (::fstatat(directory, lockName.constData(), &named, AT_SYMLINK_NOFOLLOW) != 0 || named.st_dev != held.st_dev
            || named.st_ino != held.st_ino) {
            ::close(fd);
            continue;
        }
        // Third review T20: a file at the name that holds anything but a
        // lock record is someone's own; it is left as it is.
        if (!fresh) {
            if (!isLockRecord(readLock(fd))) {
                ::close(fd);
                ::close(directory);
                return fail(QStringLiteral("%1 is not a lock file Tavern made; it is left as it is").arg(QFile::decodeName(lockPath)));
            }
            const QByteArray record = lockRecord();
            if (::ftruncate(fd, 0) != 0 || ::pwrite(fd, record.constData(), std::size_t(record.size()), 0) != record.size()) {
                ::close(fd);
                ::close(directory);
                return fail(QStringLiteral("cannot write %1").arg(QFile::decodeName(lockPath)));
            }
        }
        lock = fd;
    }
    ::close(directory);
    if (lock < 0)
        return fail(QStringLiteral("%1 kept changing while Tavern tried to lock it").arg(QFile::decodeName(lockPath)));
    if (testing::listenerCheckpoint)
        testing::listenerCheckpoint(u"probed");
    int fd = bindListener(native);
    if (fd < 0 && errno == EADDRINUSE) {
        // Something has the name. A socket of this user nobody listens on
        // is what a crashed Tavern left: removed, under the lock, and bound
        // again. A live listener (a Tavern from before the lock) keeps it.
        struct stat stale{};
        if (someoneListens(native)) {
            ::close(lock);
            return fail(QStringLiteral("another Tavern window is already waiting for a login"));
        }
        if (::lstat(native.constData(), &stale) != 0 || !S_ISSOCK(stale.st_mode) || stale.st_uid != ::getuid()) {
            ::close(lock);
            return fail(QStringLiteral("%1 is not a socket of this user; it is left as it is").arg(path));
        }
        ::unlink(native.constData());
        fd = bindListener(native);
    }
    if (fd < 0) {
        const int why = errno;
        ::close(lock);
        return fail(QStringLiteral("cannot listen on %1: %2").arg(path, QString::fromLocal8Bit(std::strerror(why))));
    }
    // The file just bound, for close(): only it is ever removed.
    struct stat bound{};
    if (::lstat(native.constData(), &bound) != 0 || !S_ISSOCK(bound.st_mode)) {
        ::close(fd);
        ::close(lock);
        return fail(QStringLiteral("%1 changed while it was being made").arg(path));
    }
    ::chmod(native.constData(), 0600);
    m_listenFd = fd;
    m_lockFd = lock;
    m_path = path;
    m_socketDevice = bound.st_dev;
    m_socketInode = bound.st_ino;
    m_notifier = new QSocketNotifier(qintptr(fd), QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &CallbackListener::accept);
    qCInfo(lcLoginChannel) << "waiting for the browser's callback on" << path;
    return true;
}

void CallbackListener::close()
{
    if (m_listenFd < 0)
        return;
    // Later, not now: close() is reached from inside a connection's
    // handler (a callback that ends the login stops the waiting); the
    // notifier goes with the next event loop turn, and the connections
    // belong to the listener, so they outlive their own handler.
    m_notifier->setEnabled(false);
    m_notifier->deleteLater();
    m_notifier = nullptr;
    // Only the socket this listener bound: a socket that took the name
    // since stays (second review R20).
    const QByteArray native = QFile::encodeName(m_path);
    struct stat named{};
    if (::lstat(native.constData(), &named) == 0 && named.st_dev == m_socketDevice && named.st_ino == m_socketInode)
        ::unlink(native.constData());
    ::close(m_listenFd);
    m_listenFd = -1;
    // The name is free for the next window once the socket is gone; the
    // lock file is removed while still held (listen() checks that the file
    // it locked is the one at the name), so nothing is left behind. Only
    // the file this listener holds (third review T20): an entry that took
    // the name since stays.
    struct stat lockHeld{}, lockNamed{};
    const QByteArray lockPath = native + ".lock";
    if (::fstat(m_lockFd, &lockHeld) == 0 && ::lstat(lockPath.constData(), &lockNamed) == 0 && lockHeld.st_dev == lockNamed.st_dev
        && lockHeld.st_ino == lockNamed.st_ino)
        ::unlink(lockPath.constData());
    ::close(m_lockFd);
    m_lockFd = -1;
    m_path.clear();
}

void CallbackListener::accept()
{
    while (m_listenFd >= 0) {
        const int connection = ::accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (connection < 0) {
            if (errno == EINTR)
                continue;
            break; // EAGAIN: none left
        }
        // The connection belongs to the listener, so closing the listening
        // socket does not take an open connection with it.
        auto *socket = new QLocalSocket(this);
        if (!socket->setSocketDescriptor(connection, QLocalSocket::ConnectedState, QIODevice::ReadWrite)) {
            ::close(connection);
            socket->deleteLater();
            continue;
        }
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
