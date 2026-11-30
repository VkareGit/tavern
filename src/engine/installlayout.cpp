// SPDX-License-Identifier: GPL-3.0-or-later
#include "installlayout.h"

namespace tavern {

namespace {

constexpr QStringView appShell = u"Hearthstone.app/";
constexpr QStringView gameData = u"Hearthstone.app/Contents/Resources/Data/";
constexpr QStringView playerIcon = u"Hearthstone.app/Contents/Resources/PlayerIcon.icns";
constexpr QStringView betaLauncher = u"Hearthstone Beta Launcher.app/";
constexpr QStringView dataTarget = u"Bin/Hearthstone_Data/";
constexpr QStringView playerIconTarget = u"Bin/Hearthstone_Data/Resources/PlayerIcon.icns";

} // namespace

QStringList installTags(QStringView locale)
{
    return {QString::fromLatin1(installPlatformTag), locale.toString(), QString::fromLatin1(installChannelTag)};
}

QLatin1StringView installRuleName(InstallRule rule)
{
    switch (rule) {
    case InstallRule::GameData: return QLatin1StringView("game-data");
    case InstallRule::PlayerIcon: return QLatin1StringView("player-icon");
    case InstallRule::SamePath: return QLatin1StringView("same-path");
    case InstallRule::DropAppShell: return QLatin1StringView("drop-app-shell");
    case InstallRule::DropBetaLauncher: return QLatin1StringView("drop-beta-launcher");
    }
    return QLatin1StringView("unknown");
}

bool isSafeRelativePath(QStringView path)
{
    if (path.isEmpty() || path.startsWith(u'/'))
        return false;
    for (const QChar c : path) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f)
            return false;
    }
    for (const QStringView segment : path.tokenize(u'/')) {
        if (segment.isEmpty() || segment == u"." || segment == u"..")
            return false;
    }
    return true;
}

Result<InstallTarget> installTarget(QStringView source)
{
    if (!isSafeRelativePath(source))
        return makeError(ErrorKind::Malformed,
                         QStringLiteral("install layout: the manifest path '%1' is not a safe relative path").arg(source.left(200)));
    // The rest after the Data/ prefix is non-empty: a safe path cannot end
    // in '/', so a path that starts with the prefix is longer than it.
    if (source.startsWith(gameData))
        return InstallTarget{InstallRule::GameData, dataTarget.toString().append(source.sliced(gameData.size()))};
    if (source == playerIcon)
        return InstallTarget{InstallRule::PlayerIcon, playerIconTarget.toString()};
    if (source.startsWith(appShell))
        return InstallTarget{InstallRule::DropAppShell, {}};
    if (source.startsWith(betaLauncher))
        return InstallTarget{InstallRule::DropBetaLauncher, {}};
    return InstallTarget{InstallRule::SamePath, source.toString()};
}

} // namespace tavern
