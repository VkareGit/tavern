// SPDX-License-Identifier: GPL-3.0-or-later
#include "places.h"

#include "atomicfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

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

// The names Tavern itself puts into a Tavern folder, besides the marker.
bool ownName(const QString &name)
{
    static const QString token = QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern-token");
    static const QString side = QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern");
    return name == QLatin1String(gameDirectoryName) || name == QLatin1String(gameHomeName) || name == QLatin1String(storeName)
        || name == QLatin1String(markerName) || name == token || name == side
        // A part being written by an atomic write (atomicfile.h) or left by
        // a killed one.
        || name.endsWith(QLatin1String(".tavern-part"))
        // The store on its way in from an earlier install (foldermove.h).
        || name == QLatin1String(storeName) + QStringLiteral(".tavern-incoming");
}

} // namespace

QString defaultSettingsPath()
{
    return xdgBase("XDG_CONFIG_HOME", ".config") + QStringLiteral("/tavern/settings.json");
}

QString defaultFolder()
{
    return xdgBase("XDG_DATA_HOME", ".local/share") + QStringLiteral("/tavern");
}

Places legacyPlaces()
{
    const QString data = defaultFolder();
    return Places{data + QLatin1Char('/') + QLatin1String(gameDirectoryName), data + QLatin1Char('/') + QLatin1String(gameHomeName),
                  xdgBase("XDG_CACHE_HOME", ".cache") + QStringLiteral("/tavern/store")};
}

QString defaultStandIns()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/stubs");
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
    contents.marker = QFileInfo(dir.filePath(QLatin1String(markerName))).isFile();
    contents.installState = QFileInfo(dir.filePath(QLatin1String(gameDirectoryName) + QStringLiteral("/.tavern/install.json"))).isFile();
    contents.store = QFileInfo(dir.filePath(QLatin1String(storeName) + QStringLiteral("/tavern-store.json"))).isFile();
    contents.token = QFileInfo(dir.filePath(QStringLiteral(".") + QLatin1String(gameDirectoryName) + QStringLiteral(".tavern-token"))).isFile();
    for (const QString &name : entries)
        if (!ownName(name))
            contents.foreign.append(name);
    return contents;
}

QString writeMarker(const QString &folder, const QString &moveId)
{
    QJsonObject object{{QStringLiteral("format"), 1}};
    if (!moveId.isEmpty())
        object.insert(QStringLiteral("move"), moveId);
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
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
