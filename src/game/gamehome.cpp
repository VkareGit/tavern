// SPDX-License-Identifier: GPL-3.0-or-later
// See gamehome.h for the sources.

#include "gamehome.h"

#include "atomicfile.h"
#include "keyvaluelines.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLatin1StringView>

#include <cerrno>
#include <cstring>

#include <sys/stat.h>

namespace tavern::game {

namespace {

const QByteArrayView qualityKey = "graphicsquality";
// GraphicsQuality.Low in Blizzard.T5.GraphicsManagerInterface.dll.
const QByteArrayView qualityLowLine = "graphicsquality=0";

Failure directoryFailure(const QString &path, const char *what, int error)
{
    return makeFailure(GameError::FileError, path + QLatin1StringView(": ") + QLatin1StringView(what) +
                                                 QLatin1StringView(": ") + QString::fromLocal8Bit(std::strerror(error)));
}

// mkdir -p with mode 0700 for every directory it creates. QDir::mkpath is
// not used because it creates with 0777 minus the umask, and the game's home
// holds its prefs and telemetry id.
GameStatus makeDirectories(const QString &path)
{
    const QString clean = QDir::cleanPath(path);
    qsizetype next = 1;
    while (next <= clean.size()) {
        qsizetype end = clean.indexOf(QLatin1Char('/'), next);
        if (end < 0)
            end = clean.size();
        const QString prefix = clean.first(end);
        next = end + 1;
        const QByteArray encoded = QFile::encodeName(prefix);
        if (::mkdir(encoded.constData(), 0700) == 0)
            continue;
        const int error = errno;
        struct stat info {};
        if (error == EEXIST && ::stat(encoded.constData(), &info) == 0 && S_ISDIR(info.st_mode))
            continue;
        if (error == EEXIST)
            return makeFailure(GameError::FileError, prefix + QLatin1StringView(": exists and is not a directory"));
        return directoryFailure(prefix, "cannot create the directory", error);
    }
    return {};
}

QString join(const QString &root, const char *relative)
{
    return root + QLatin1Char('/') + QLatin1StringView(relative);
}

} // namespace

GameStatus makePrivateDirectories(const QString &path)
{
    return makeDirectories(path);
}

GameDirectories gameDirectoriesUnder(const QString &homeRoot)
{
    const QString root = QDir::cleanPath(homeRoot);
    return GameDirectories{root, join(root, ".config"), join(root, ".cache"), join(root, ".local/share"),
                           join(root, ".local/state")};
}

GameResult<GameDirectories> prepareGameHome(const QString &homeRoot)
{
    if (!QDir::isAbsolutePath(homeRoot))
        return makeFailure(GameError::Unsupported, QLatin1StringView("game home: the root must be an absolute path"));
    const GameDirectories directories = gameDirectoriesUnder(homeRoot);
    for (const QString &directory : {directories.home, directories.configHome, directories.cacheHome,
                                     directories.dataHome, directories.stateHome}) {
        if (auto made = makeDirectories(directory); !made)
            return made.failure();
    }
    return directories;
}

GameLaunch gameLaunch(const GameProfile &profile, const QProcessEnvironment &session)
{
    const GameDirectories directories = gameDirectoriesUnder(profile.homeRoot);
    QProcessEnvironment environment = session;
    environment.insert(QStringLiteral("HOME"), directories.home);
    environment.insert(QStringLiteral("XDG_CONFIG_HOME"), directories.configHome);
    environment.insert(QStringLiteral("XDG_CACHE_HOME"), directories.cacheHome);
    environment.insert(QStringLiteral("XDG_DATA_HOME"), directories.dataHome);
    environment.insert(QStringLiteral("XDG_STATE_HOME"), directories.stateHome);
    // Set even when the session already has the same value: the game must
    // see exactly the name its token was encrypted for, and an absent USER
    // would send Mono to the passwd entry instead.
    environment.insert(QStringLiteral("USER"), profile.user.name());
    return GameLaunch{profile.gameDirectory + QLatin1StringView("/Bin/Hearthstone.x86_64"), {},
                      profile.gameDirectory, environment};
}

QString optionsFilePath(const GameDirectories &directories)
{
    // The string {0}/Library/Preferences/Blizzard/Hearthstone of
    // Assembly-CSharp.dll, with {0} = $HOME (the file appeared in the HOME
    // given in our trials with a copy of the game).
    return directories.home + QLatin1StringView("/Library/Preferences/Blizzard/Hearthstone/options.txt");
}

std::optional<QByteArray> optionsWithDefaultQuality(const std::optional<QByteArray> &existing)
{
    if (!existing)
        return qualityLowLine.toByteArray() + '\n';

    const QByteArrayList lines = splitLines(*existing);
    qsizetype emptyLine = -1;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (!hasKey(lines[i], qualityKey))
            continue;
        const QByteArrayView value = QByteArrayView(lines[i]).sliced(lines[i].indexOf('=') + 1).trimmed();
        if (!value.isEmpty())
            return std::nullopt;
        if (emptyLine < 0)
            emptyLine = i;
    }

    if (emptyLine >= 0) {
        // Replace the empty line where it is instead of adding a second
        // graphicsquality line; nothing else changes.
        QByteArray text;
        qsizetype start = 0;
        for (qsizetype i = 0; i < lines.size(); ++i) {
            const qsizetype end = existing->indexOf('\n', start);
            const qsizetype lineEnd = end < 0 ? existing->size() : end + 1;
            if (i == emptyLine) {
                const bool crlf = end > 0 && existing->at(end - 1) == '\r';
                text += qualityLowLine;
                text += crlf ? "\r\n" : (end < 0 ? "" : "\n");
            } else {
                text += QByteArrayView(*existing).sliced(start, lineEnd - start);
            }
            start = lineEnd;
        }
        return text;
    }

    QByteArray text = *existing;
    if (!text.isEmpty() && !text.endsWith('\n'))
        text += '\n';
    text += qualityLowLine;
    text += '\n';
    return text;
}

GameResult<GraphicsQualityChange> ensureDefaultGraphicsQuality(const GameDirectories &directories)
{
    const QString path = optionsFilePath(directories);
    std::optional<QByteArray> existing;
    if (auto read = readSmallFile(path, maxOptionsFileSize); read)
        existing = std::move(read).value();
    else if (read.failure().kind != GameError::NotFound)
        return read.failure();

    const auto updated = optionsWithDefaultQuality(existing);
    if (!updated)
        return GraphicsQualityChange::Kept;
    if (auto made = makeDirectories(QFileInfo(path).absolutePath()); !made)
        return made.failure();
    const auto bytes = std::span(reinterpret_cast<const unsigned char *>(updated->constData()),
                                 static_cast<std::size_t>(updated->size()));
    if (auto written = writeFileAtomically(path, bytes, 0644); !written)
        return written.failure();
    return GraphicsQualityChange::SetToLow;
}

} // namespace tavern::game
