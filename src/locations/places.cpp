// SPDX-License-Identifier: GPL-3.0-or-later
#include "places.h"

#include "programdir.h"

#include "atomicfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>

#include <sys/stat.h>
#include <unistd.h>

#include <span>

namespace tavern::locations {

namespace {

QString xdgBase(const char *variable, const char *fallback)
{
    const QString value = qEnvironmentVariable(variable);
    if (!value.isEmpty() && QDir::isAbsolutePath(value))
        return QDir::cleanPath(value);
    return QDir::cleanPath(QDir::homePath() + QLatin1Char('/') + QLatin1String(fallback));
}

} // namespace

// The names Tavern itself puts into a Tavern folder, besides the marker.
bool isOwnName(const QString &name)
{
    static const QString token = QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern-token");
    static const QString side = QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern");
    return name == QLatin1String(gameDirectoryName) || name == QLatin1String(gameHomeName) || name == QLatin1String(storeName)
        || name == QLatin1String(markerName) || name == token || name == side
        // A part being written by an atomic write (atomicfile.h) or left by
        // a killed one.
        || name.endsWith(QLatin1String(".tavern-part"))
        // The store on its way in from an earlier install (foldermove.h):
        // the name an earlier version used, and the staging directory of
        // today's.
        || name == QLatin1String(storeName) + QStringLiteral(".tavern-incoming")
        || name.startsWith(QStringLiteral(".") + QLatin1String(storeName) + QStringLiteral(".tavern-incoming-"))
        // A probe of the folder check a kill left (foldercheck.h).
        || name.startsWith(QLatin1String(".tavern-probe-"));
}

namespace {

// lstat(2): what is there under the name itself.
bool lstatIs(const QString &path, mode_t type, struct stat *out = nullptr)
{
    struct stat status{};
    if (::lstat(QFile::encodeName(path).constData(), &status) != 0 || (status.st_mode & S_IFMT) != type)
        return false;
    if (out)
        *out = status;
    return true;
}

} // namespace

QString defaultSettingsPath()
{
    return xdgBase("XDG_CONFIG_HOME", ".config") + QStringLiteral("/tavern/settings.json");
}

QString gamesFolder()
{
    return QDir::cleanPath(QDir::homePath() + QStringLiteral("/Games"));
}

QString legacyFolder()
{
    return xdgBase("XDG_DATA_HOME", ".local/share") + QStringLiteral("/tavern");
}

Places legacyPlaces()
{
    const QString data = legacyFolder();
    return Places{data + QLatin1Char('/') + QLatin1String(gameDirectoryName), data + QLatin1Char('/') + QLatin1String(gameHomeName),
                  xdgBase("XDG_CACHE_HOME", ".cache") + QStringLiteral("/tavern/store")};
}

QString defaultStandIns()
{
    return programDirectory() + QStringLiteral("/stubs");
}

Places placesIn(const QString &folder)
{
    const QString root = absolutePath(folder);
    return Places{root + QLatin1Char('/') + QLatin1String(gameDirectoryName), root + QLatin1Char('/') + QLatin1String(gameHomeName),
                  root + QLatin1Char('/') + QLatin1String(storeName)};
}

QString absolutePath(const QString &path)
{
    if (path.isEmpty())
        return {};
    QString expanded = path;
    if (expanded == QLatin1String("~") || expanded.startsWith(QLatin1String("~/")))
        expanded = QDir::homePath() + expanded.mid(1);
    return QDir::cleanPath(QDir(expanded).absolutePath());
}

QString shownPath(const QString &path)
{
    const QString home = QDir::cleanPath(QDir::homePath());
    if (path == home)
        return QStringLiteral("~");
    if (home != QLatin1String("/") && path.startsWith(home + QLatin1Char('/')))
        return QLatin1Char('~') + path.mid(home.size());
    return path;
}

bool isSameOrBelow(const QString &inner, const QString &outer)
{
    if (inner == outer)
        return true;
    if (outer == QLatin1String("/"))
        return inner.startsWith(QLatin1Char('/'));
    return inner.startsWith(outer + QLatin1Char('/'));
}

FolderContents lookInto(const QString &folder)
{
    FolderContents contents;
    const QFileInfo info(folder);
    contents.exists = info.exists() || info.isSymLink();
    contents.directory = info.isDir();
    if (!contents.directory)
        return contents;
    const QDir dir(folder);
    const QStringList entries = dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    contents.empty = entries.isEmpty();
    contents.marker = lstatIs(dir.filePath(QLatin1String(markerName)), S_IFREG);
    const QString game = dir.filePath(QLatin1String(gameDirectoryName));
    contents.installState = lstatIs(game, S_IFDIR) && lstatIs(game + QStringLiteral("/.tavern"), S_IFDIR)
                            && lstatIs(game + QStringLiteral("/.tavern/install.json"), S_IFREG);
    const QString store = dir.filePath(QLatin1String(storeName));
    contents.store = lstatIs(store, S_IFDIR) && lstatIs(store + QStringLiteral("/tavern-store.json"), S_IFREG);
    struct stat token{};
    contents.token = lstatIs(dir.filePath(QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern-token")), S_IFREG, &token)
                     && token.st_uid == ::geteuid();
    if (contents.marker) {
        auto bytes = game::readSmallFile(dir.filePath(QLatin1String(markerName)), 4096);
        if (bytes)
            contents.markerId = QJsonDocument::fromJson(bytes.value()).object().value(QStringLiteral("id")).toString();
    }
    for (const QString &name : entries)
        if (!isOwnName(name))
            contents.foreign.append(name);
    return contents;
}

QByteArray markerBytes(const QString &moveId, const QString &folderId)
{
    QJsonObject object{{QStringLiteral("format"), 1}};
    if (!folderId.isEmpty())
        object.insert(QStringLiteral("id"), folderId);
    if (!moveId.isEmpty())
        object.insert(QStringLiteral("move"), moveId);
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

QString newId()
{
    return QStringLiteral("%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'));
}

QString writeMarker(const QString &folder, const QString &moveId, const QString &folderId)
{
    const QByteArray bytes = markerBytes(moveId, folderId);
    const auto written = game::writeFileAtomically(
        folder + QLatin1Char('/') + QLatin1String(markerName),
        std::span(reinterpret_cast<const unsigned char *>(bytes.constData()), std::size_t(bytes.size())), 0644);
    return written ? QString() : written.failure().message;
}

QString markerMoveId(const QString &folder)
{
    auto bytes = game::readSmallFile(folder + QLatin1Char('/') + QLatin1String(markerName), 4096);
    if (!bytes)
        return {};
    return QJsonDocument::fromJson(bytes.value()).object().value(QStringLiteral("move")).toString();
}

} // namespace tavern::locations
