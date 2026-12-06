// SPDX-License-Identifier: GPL-3.0-or-later
#include "gamestatus.h"

#include <QDir>
#include <QFileInfo>

#include "bpsv.h"
#include "installer.h"
#include "tokenfile.h"

namespace tavern::install {

bool GameStatusReport::updateAvailable() const
{
    if (!state)
        return false;
    if ((!region.isEmpty() && region != state->region) || (!locale.isEmpty() && locale != state->locale))
        return true;
    return available && available->buildConfig != state->buildConfig;
}

GameStatusReport checkGameStatus(const StatusSettings &settings)
{
    GameStatusReport report;
    report.gameDir = QDir::cleanPath(QDir(settings.gameDir).absolutePath());
    report.directoryExists = QFileInfo(report.gameDir).isDir();
    if (report.directoryExists) {
        auto state = readInstallState(report.gameDir);
        if (!state)
            report.stateError = state.error().message;
        else
            report.state = *state;
    }
    // The token lives beside the directory (src/game/tokenplace.h), so a
    // login made before the first install counts too.
    report.tokenPresent = game::tokenFilePresent(report.gameDir);
    if (!settings.loginRecord.isEmpty()) {
        report.lastGameLogin = game::readLoginRecord(settings.loginRecord);
        report.loginRefused = report.tokenPresent && game::savedLoginRefused(settings.loginRecord, report.gameDir);
    }
    report.interruptedInstall = QFileInfo(sideDirectory(report.gameDir) + QStringLiteral("/next")).isDir();
    report.lock = launch::currentLockHolder(report.gameDir);
    report.region = !settings.region.isEmpty() ? settings.region : report.state ? report.state->region : QStringLiteral("eu");
    report.locale = !settings.locale.isEmpty() ? settings.locale : report.state ? report.state->locale : QStringLiteral("enUS");
    if (settings.offline)
        return report;

    NetworkSourceOptions options = settings.network;
    options.region = report.region;
    NetworkSource source(options);
    report.patchServiceAuthenticated = source.patchAuthenticated();
    auto body = source.patchTable(u"versions");
    if (!body) {
        report.versionError = body.error().within(QStringLiteral("versions"));
        return report;
    }
    auto table = parseBpsv(*body);
    if (!table) {
        report.versionError = table.error().within(QStringLiteral("versions"));
        return report;
    }
    auto version = findVersion(*table, report.region);
    if (!version) {
        report.versionError = version.error().within(QStringLiteral("versions"));
        return report;
    }
    report.available = *version;
    return report;
}

} // namespace tavern::install
