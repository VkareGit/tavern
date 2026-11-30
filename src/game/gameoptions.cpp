// SPDX-License-Identifier: GPL-3.0-or-later
// See gameoptions.h for the sources.

#include "gameoptions.h"

#include "atomicfile.h"
#include "keyvaluelines.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#include <sys/stat.h>

namespace tavern::game {

namespace {

constexpr GameOptionKey keys[] = {
    {GameOption::GraphicsQuality, "graphicsquality", QLatin1StringView("Assembly-CSharp.dll (Option.GFX_QUALITY), tools/game_options_keys.json")},
    {GameOption::FrameRateLimit, "targetframerate", QLatin1StringView("Assembly-CSharp.dll, tools/game_options_keys.json")},
    {GameOption::VSync, "vsync", QLatin1StringView("Assembly-CSharp.dll, tools/game_options_keys.json")},
    {GameOption::SoundVolume, "soundvolume", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::MusicVolume, "musicvolume", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::EffectsVolume, "soundeffectvolume", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::DialogueVolume, "dialogvolume", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::AmbienceVolume, "ambiencevolume", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::MonoSound, "soundmonoenabled", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::BackgroundSound, "backgroundsound", QLatin1StringView("Assembly-CSharp.dll (SoundManager), tools/game_options_keys.json")},
    {GameOption::ScreenShake, "ScreenshakeEnabled", QLatin1StringView("Assembly-CSharp.dll, tools/game_options_keys.json")},
    {GameOption::StreamerMode, "streamerMode", QLatin1StringView("Assembly-CSharp.dll, tools/game_options_keys.json")},
    {GameOption::NarrativeAutoplay, "spjNarrativeAutoplay",
     QLatin1StringView("Assembly-CSharp.dll, tools/game_options_keys.json")},
    {GameOption::SignatureText, "SignatureDisplayPreference",
     QLatin1StringView("Assembly-CSharp.dll, tools/game_options_keys.json")},
};

// The file format from which the game no longer migrates a volume
// (OptionsMigration V3 music, V4 master; see gameoptions.h).
constexpr int musicMigratedFrom = 3;
constexpr int masterMigratedFrom = 4;

QByteArray fraction(double value)
{
    // Four decimals are finer than any slider; the dot regardless of the
    // locale Tavern runs in (QByteArray::number is not localised).
    QByteArray text = QByteArray::number(std::clamp(value, 0.0, 1.0), 'f', 4);
    while (text.endsWith('0'))
        text.chop(1);
    if (text.endsWith('.'))
        text += '0';
    return text;
}

constexpr int recordFormat = 1;
constexpr qint64 maxRecordBytes = 64 * 1024;

// mkdir -p, 0700 for what it creates (the game's home is private).
GameStatus makePrivateDirectories(const QString &path)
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
        return makeFailure(GameError::FileError, prefix + QLatin1StringView(": cannot create the directory: ") +
                                                     QString::fromLocal8Bit(std::strerror(error)));
    }
    return {};
}

GameStatus writeText(const QString &path, const QByteArray &text)
{
    if (auto made = makePrivateDirectories(QFileInfo(path).absolutePath()); !made)
        return made.failure();
    return writeFileAtomically(path, std::span(reinterpret_cast<const unsigned char *>(text.constData()), std::size_t(text.size())),
                               0644);
}

bool exactKey(QByteArrayView line, QByteArrayView key)
{
    const auto found = keyOf(line);
    return found && *found == key;
}

// The record: option name -> the setting's value last applied (null: the
// game decides). A missing or unreadable record counts as empty, which only
// makes the next start treat every setting as new.
QJsonObject readRecord(const QString &path)
{
    auto bytes = readSmallFile(path, maxRecordBytes);
    if (!bytes)
        return {};
    const QJsonObject object = QJsonDocument::fromJson(bytes.value()).object();
    if (object.value(QStringLiteral("format")).toInt() != recordFormat)
        return {};
    return object;
}

QJsonValue jsonOf(const std::optional<int> &value)
{
    return value ? QJsonValue(*value) : QJsonValue(QJsonValue::Null);
}

} // namespace

std::span<const GameOptionKey> gameOptionKeys()
{
    return keys;
}

QByteArrayView keyOf(GameOption option)
{
    for (const GameOptionKey &row : keys)
        if (row.option == option)
            return row.key;
    return {};
}

bool isSupported(GameOption option)
{
    return !keyOf(option).isEmpty();
}

QString nameOf(GameOption option)
{
    switch (option) {
    case GameOption::GraphicsQuality: return QStringLiteral("graphics-quality");
    case GameOption::FrameRateLimit: return QStringLiteral("frame-rate-limit");
    case GameOption::VSync: return QStringLiteral("vsync");
    case GameOption::SoundVolume: return QStringLiteral("sound-volume");
    case GameOption::MusicVolume: return QStringLiteral("music-volume");
    case GameOption::EffectsVolume: return QStringLiteral("effects-volume");
    case GameOption::DialogueVolume: return QStringLiteral("dialogue-volume");
    case GameOption::AmbienceVolume: return QStringLiteral("ambience-volume");
    case GameOption::MonoSound: return QStringLiteral("mono-sound");
    case GameOption::BackgroundSound: return QStringLiteral("background-sound");
    case GameOption::ScreenShake: return QStringLiteral("screen-shake");
    case GameOption::StreamerMode: return QStringLiteral("streamer-mode");
    case GameOption::NarrativeAutoplay: return QStringLiteral("narrative-autoplay");
    case GameOption::SignatureText: return QStringLiteral("signature-text");
    }
    return QStringLiteral("unknown");
}

QByteArray encodeOption(GameOption option, int value, int fileVersion)
{
    switch (option) {
    case GameOption::SoundVolume: {
        const double wanted = value / 100.0;
        return fraction(fileVersion < masterMigratedFrom ? std::pow(wanted, 1.75) : wanted);
    }
    case GameOption::MusicVolume: {
        const double wanted = value / 100.0;
        return fraction(fileVersion < musicMigratedFrom ? wanted * 0.5 : wanted);
    }
    case GameOption::EffectsVolume:
    case GameOption::DialogueVolume:
    case GameOption::AmbienceVolume:
        return fraction(value / 100.0);
    case GameOption::MonoSound:
    case GameOption::BackgroundSound:
    case GameOption::ScreenShake:
    case GameOption::StreamerMode:
    case GameOption::NarrativeAutoplay:
        return value != 0 ? QByteArrayLiteral("True") : QByteArrayLiteral("False");
    case GameOption::GraphicsQuality:
    case GameOption::FrameRateLimit:
    case GameOption::VSync:
    case GameOption::SignatureText:
        break;
    }
    return QByteArray::number(value);
}

std::optional<QByteArray> optionValue(QByteArrayView text, QByteArrayView key)
{
    std::optional<QByteArray> found;
    for (const QByteArray &line : splitLines(text)) {
        if (!exactKey(line, key))
            continue;
        const QByteArray value = QByteArrayView(line).sliced(line.indexOf('=') + 1).trimmed().toByteArray();
        if (!value.isEmpty())
            found = value;
    }
    return found;
}

std::optional<QByteArray> optionsWithValues(const std::optional<QByteArray> &existing,
                                           const QList<QPair<QByteArray, std::optional<QByteArray>>> &changes)
{
    const QByteArray original = existing.value_or(QByteArray());
    QByteArray text;
    QList<bool> seen(changes.size(), false);
    qsizetype start = 0;
    while (start < original.size()) {
        qsizetype end = original.indexOf('\n', start);
        const qsizetype next = end < 0 ? original.size() : end + 1;
        QByteArrayView line = QByteArrayView(original).sliced(start, (end < 0 ? original.size() : end) - start);
        const bool crlf = line.endsWith('\r');
        if (crlf)
            line.chop(1);
        qsizetype match = -1;
        for (qsizetype i = 0; i < changes.size() && match < 0; ++i)
            if (exactKey(line, changes.at(i).first))
                match = i;
        if (match < 0) {
            text += QByteArrayView(original).sliced(start, next - start);
        } else if (changes.at(match).second) {
            seen[match] = true;
            text += changes.at(match).first + '=' + *changes.at(match).second;
            if (end >= 0)
                text += crlf ? "\r\n" : "\n";
        }
        // A removed key's line is dropped with its line end.
        start = next;
    }
    for (qsizetype i = 0; i < changes.size(); ++i) {
        if (seen.at(i) || !changes.at(i).second)
            continue;
        if (!text.isEmpty() && !text.endsWith('\n'))
            text += '\n';
        text += changes.at(i).first + '=' + *changes.at(i).second + '\n';
    }
    if (existing && text == *existing)
        return std::nullopt;
    if (!existing && text.isEmpty())
        return std::nullopt;
    return text;
}

QString appliedRecordPath(const GameDirectories &directories)
{
    return directories.stateHome + QStringLiteral("/tavern/") + QLatin1StringView(appliedRecordName);
}

GameResult<AppliedOptions> applyGameOptions(const GameDirectories &directories, const QList<WantedOption> &wanted)
{
    const QString optionsPath = optionsFilePath(directories);
    std::optional<QByteArray> existing;
    if (auto read = readSmallFile(optionsPath, maxOptionsFileSize); read)
        existing = std::move(read).value();
    else if (read.failure().kind != GameError::NotFound)
        return read.failure();

    const QString recordPath = appliedRecordPath(directories);
    const QJsonObject record = readRecord(recordPath);
    QJsonObject next = record;
    next.insert(QStringLiteral("format"), recordFormat);

    // The file's format, for the volume migration (gameoptions.h).
    int fileVersion = 0;
    if (existing)
        if (const auto version = optionValue(*existing, "clientOptionsVersion"))
            fileVersion = version->toInt();

    AppliedOptions applied;
    QList<QPair<QByteArray, std::optional<QByteArray>>> changes;
    for (const WantedOption &option : wanted) {
        if (!isSupported(option.option)) {
            applied.unsupported.append(option.option);
            continue;
        }
        const QByteArray key = keyOf(option.option).toByteArray();
        const QString name = nameOf(option.option);
        const std::optional<QByteArray> value =
            option.value ? std::optional<QByteArray>(encodeOption(option.option, *option.value, fileVersion)) : std::nullopt;
        // Changed in Tavern since it was last applied (or, the first time,
        // chosen away from Tavern's default). Otherwise whatever the file
        // says is the player's choice in the game and stays...
        const bool changed = record.contains(name) ? record.value(name) != jsonOf(option.value) : !option.atDefault;
        // ...unless the file names nothing for a value Tavern wants there:
        // graphics quality always (a game without one draws Medium), the others when the player chose them in Tavern.
        const bool missing = value && (option.option == GameOption::GraphicsQuality || !option.atDefault) &&
                             (!existing || !optionValue(*existing, key));
        const bool write = changed || missing;
        if (write)
            changes.append({key, value});
        next.insert(name, jsonOf(option.value));
    }

    if (!changes.isEmpty()) {
        if (const auto text = optionsWithValues(existing, changes)) {
            if (auto written = writeText(optionsPath, *text); !written)
                return written.failure();
            for (const auto &change : std::as_const(changes))
                applied.changed.append(change.second ? QString::fromUtf8(change.first + '=' + *change.second)
                                                     : QStringLiteral("-") + QString::fromUtf8(change.first));
        }
    }
    if (next != record) {
        if (auto written = writeText(recordPath, QJsonDocument(next).toJson(QJsonDocument::Compact) + '\n'); !written)
            return written.failure();
    }
    return applied;
}

} // namespace tavern::game
