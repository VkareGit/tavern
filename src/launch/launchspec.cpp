// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-8 F1, F2, F3, F6, F7 and decision-10; see
// launchspec.h.

#include "launchspec.h"

#include "atomicfile.h"
#include "gamehome.h"
#include "keyvaluelines.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

namespace tavern::launch {

LaunchResult<QStringList> splitCommandPrefix(const QString &prefix)
{
    // Before any quoting rule (review N4): a control character inside
    // quotes or after a backslash is refused the same as outside them; a
    // NUL would end the argument the process sees early. Tab separates
    // words.
    for (const QChar c : prefix)
        if ((c.unicode() < 0x20 && c != QLatin1Char('\t')) || c.unicode() == 0x7f)
            return makeLaunchFailure(LaunchError::InvalidSetting,
                                     QStringLiteral("the command prefix holds a line break, NUL or other control character"),
                                     QStringLiteral("Write the prefix on one line."));
    QStringList words;
    QString word;
    bool inWord = false;
    enum class Quote { None, Single, Double } quote = Quote::None;
    for (qsizetype i = 0; i < prefix.size(); ++i) {
        const QChar c = prefix.at(i);
        if (quote == Quote::Single) {
            if (c == QLatin1Char('\''))
                quote = Quote::None;
            else
                word += c;
            continue;
        }
        if (c == QLatin1Char('\\')) {
            if (i + 1 >= prefix.size())
                return makeLaunchFailure(LaunchError::InvalidSetting, QStringLiteral("the command prefix ends with a backslash"),
                                         QStringLiteral("Remove the trailing backslash or quote it."));
            word += prefix.at(++i);
            inWord = true;
            continue;
        }
        if (quote == Quote::Double) {
            if (c == QLatin1Char('"'))
                quote = Quote::None;
            else
                word += c;
            continue;
        }
        if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
            quote = c == QLatin1Char('\'') ? Quote::Single : Quote::Double;
            inWord = true;
        } else if (c == QLatin1Char(' ') || c == QLatin1Char('\t')) {
            if (inWord)
                words.append(word);
            word.clear();
            inWord = false;
        } else if (c == QLatin1Char('\n') || c == QLatin1Char('\r') || c == QChar(0)) {
            return makeLaunchFailure(LaunchError::InvalidSetting, QStringLiteral("the command prefix holds a line break or NUL"),
                                     QStringLiteral("Write the prefix on one line."));
        } else {
            word += c;
            inWord = true;
        }
    }
    if (quote != Quote::None)
        return makeLaunchFailure(LaunchError::InvalidSetting, QStringLiteral("the command prefix has an unterminated quote"),
                                 QStringLiteral("Close the quote in the command prefix."));
    if (inWord)
        words.append(word);
    return words;
}

const QStringList &managedVariables()
{
    static const QStringList names{QStringLiteral("HOME"),           QStringLiteral("USER"),
                                   QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("XDG_CACHE_HOME"),
                                   QStringLiteral("XDG_DATA_HOME"),   QStringLiteral("XDG_STATE_HOME")};
    return names;
}

namespace {

// Bin/Hearthstone_Data/app.info: company on the first line, product on the
// second. Unity names the Player.log directory after them.
QString defaultPlayerLog(const game::GameProfile &profile, const game::GameDirectories &directories)
{
    QString company = QStringLiteral("Blizzard Entertainment");
    QString product = QStringLiteral("Hearthstone");
    auto info = game::readSmallFile(profile.gameDirectory + QStringLiteral("/Bin/Hearthstone_Data/app.info"), 4096);
    if (info) {
        const QByteArrayList lines = game::splitLines(info.value());
        if (lines.size() >= 2 && !lines[0].trimmed().isEmpty() && !lines[1].trimmed().isEmpty() &&
            !lines[0].contains('/') && !lines[1].contains('/')) {
            company = QString::fromUtf8(lines[0].trimmed());
            product = QString::fromUtf8(lines[1].trimmed());
        }
    }
    return directories.configHome + QStringLiteral("/unity3d/") + company + QLatin1Char('/') + product +
           QStringLiteral("/Player.log");
}

QString findInPath(const QString &program, const QProcessEnvironment &environment)
{
    if (program.contains(QLatin1Char('/'))) {
        const QFileInfo info(program);
        return info.isFile() && info.isExecutable() ? info.absoluteFilePath() : QString();
    }
    const QStringList dirs = environment.value(QStringLiteral("PATH")).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    return QStandardPaths::findExecutable(program, dirs);
}

} // namespace

LaunchResult<LaunchSpec> buildLaunchSpec(const game::GameProfile &profile, const QProcessEnvironment &session,
                                         const LaunchSettings &settings, const QString &outputLog)
{
    const game::GameLaunch base = game::gameLaunch(profile, session);
    const game::GameDirectories directories = game::gameDirectoriesUnder(profile.homeRoot);

    LaunchSpec spec;
    spec.gameExecutable = base.program;
    spec.workingDirectory = base.workingDirectory;
    spec.environment = base.environment;
    spec.homeRoot = directories.home;
    spec.defaultLowGraphics = settings.defaultLowGraphics;
    spec.gameOptions = settings.gameOptions;

    static const QRegularExpression variableName(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    for (const QString &entry : settings.extraEnvironment) {
        const qsizetype equals = entry.indexOf(QLatin1Char('='));
        const QString name = equals < 0 ? entry : entry.first(equals);
        if (equals < 0 || !variableName.match(name).hasMatch())
            return makeLaunchFailure(LaunchError::InvalidSetting,
                                     QStringLiteral("the extra environment entry '%1' is not NAME=VALUE").arg(entry),
                                     QStringLiteral("Write extra variables as NAME=VALUE."));
        if (managedVariables().contains(name))
            return makeLaunchFailure(LaunchError::InvalidSetting,
                                     QStringLiteral("%1 is set by Tavern (the game's own home and the token's user) and cannot be overridden").arg(name),
                                     QStringLiteral("Remove %1 from the extra variables.").arg(name));
        spec.environment.insert(name, entry.sliced(equals + 1));
    }

    auto prefix = splitCommandPrefix(settings.commandPrefix);
    if (!prefix)
        return prefix.failure();
    spec.prefix = *prefix;

    // The arguments the game gets; -logFile moves Player.log (doc-8 F2).
    QStringList gameArguments = base.arguments + settings.gameArguments;
    spec.playerLog = defaultPlayerLog(profile, directories);
    const qsizetype logFile = gameArguments.indexOf(QStringLiteral("-logFile"));
    if (logFile >= 0 && logFile + 1 < gameArguments.size())
        spec.playerLog = gameArguments.at(logFile + 1);

    if (spec.prefix.isEmpty()) {
        spec.program = spec.gameExecutable;
        spec.arguments = gameArguments;
    } else {
        const QString found = findInPath(spec.prefix.first(), spec.environment);
        if (found.isEmpty())
            return makeLaunchFailure(LaunchError::PrefixNotFound,
                                     QStringLiteral("the command prefix's program '%1' is not in the game's PATH").arg(spec.prefix.first()));
        spec.program = found;
        spec.arguments = spec.prefix.mid(1) + QStringList{spec.gameExecutable} + gameArguments;
    }

    spec.outputLog = outputLog;
    if (spec.outputLog.isEmpty())
        spec.outputLog = directories.stateHome + QStringLiteral("/tavern/game-") +
                         QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")) + QStringLiteral(".log");
    return spec;
}

LaunchResult<PreparedLaunch> prepareGame(const LaunchSpec &spec)
{
    auto home = game::prepareGameHome(spec.homeRoot);
    if (!home)
        return makeLaunchFailure(LaunchError::FileError, home.failure().message);
    const QString logDir = QFileInfo(spec.outputLog).absolutePath();
    if (!QDir().mkpath(logDir))
        return makeLaunchFailure(LaunchError::FileError, QStringLiteral("cannot create %1").arg(logDir));
    PreparedLaunch prepared;
    if (!spec.gameOptions.isEmpty()) {
        auto applied = game::applyGameOptions(home.value(), spec.gameOptions);
        if (!applied)
            return makeLaunchFailure(LaunchError::FileError, applied.failure().message);
        prepared.optionsChanged = applied->changed;
        prepared.unsupported = applied->unsupported;
        return prepared;
    }
    if (!spec.defaultLowGraphics)
        return prepared;
    auto quality = game::ensureDefaultGraphicsQuality(home.value());
    if (!quality)
        return makeLaunchFailure(LaunchError::FileError, quality.failure().message);
    prepared.graphicsSetToLow = quality.value() == game::GraphicsQualityChange::SetToLow;
    return prepared;
}

LaunchResult<bool> prepareLaunch(const LaunchSpec &spec)
{
    auto prepared = prepareGame(spec);
    if (!prepared)
        return prepared.failure();
    return prepared->graphicsSetToLow || !prepared->optionsChanged.isEmpty();
}

QString defaultGameHomeRoot()
{
    QString data = qEnvironmentVariable("XDG_DATA_HOME");
    if (data.isEmpty() || !QDir::isAbsolutePath(data))
        data = QDir::homePath() + QStringLiteral("/.local/share");
    return data + QStringLiteral("/tavern/game-home");
}

} // namespace tavern::launch
