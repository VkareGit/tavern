// SPDX-License-Identifier: GPL-3.0-or-later
#include "launchresult.h"

namespace tavern::launch {

QString nameOf(LaunchError kind)
{
    switch (kind) {
    case LaunchError::GameDataMissing: return QStringLiteral("game-data-missing");
    case LaunchError::GameDataCorrupt: return QStringLiteral("game-data-corrupt");
    case LaunchError::PlayerMissing: return QStringLiteral("player-missing");
    case LaunchError::PlayerVersionMismatch: return QStringLiteral("player-version-mismatch");
    case LaunchError::PlayerChanged: return QStringLiteral("player-changed");
    case LaunchError::StandInMissing: return QStringLiteral("stand-in-missing");
    case LaunchError::StandInChanged: return QStringLiteral("stand-in-changed");
    case LaunchError::StandInsOutdated: return QStringLiteral("stand-ins-outdated");
    case LaunchError::DllmapMissing: return QStringLiteral("dllmap-missing");
    case LaunchError::ClientConfigMissing: return QStringLiteral("client-config-missing");
    case LaunchError::ClientConfigInvalid: return QStringLiteral("client-config-invalid");
    case LaunchError::TokenMissing: return QStringLiteral("token-missing");
    case LaunchError::InvalidSetting: return QStringLiteral("invalid-setting");
    case LaunchError::PrefixNotFound: return QStringLiteral("prefix-not-found");
    case LaunchError::FileError: return QStringLiteral("file-error");
    case LaunchError::StartFailed: return QStringLiteral("start-failed");
    case LaunchError::GameRunning: return QStringLiteral("game-running");
    case LaunchError::InstallRunning: return QStringLiteral("install-running");
    case LaunchError::SelfTestRunning: return QStringLiteral("selftest-running");
    }
    return QStringLiteral("unknown");
}

QString defaultActionFor(LaunchError kind)
{
    switch (kind) {
    case LaunchError::GameDataMissing:
        return QStringLiteral("Install the game into this directory, or point Tavern at the directory that holds Bin/.");
    case LaunchError::GameDataCorrupt:
        return QStringLiteral("Verify the install and repair the files it names.");
    case LaunchError::PlayerMissing:
    case LaunchError::PlayerVersionMismatch:
    case LaunchError::PlayerChanged:
        return QStringLiteral("Run 'tavern verify --game-dir DIR'; its repair installs the Unity player again.");
    case LaunchError::StandInMissing:
    case LaunchError::StandInChanged:
        return QStringLiteral("Run 'tavern verify --game-dir DIR'; its repair puts the stand-ins back.");
    case LaunchError::StandInsOutdated:
        return QStringLiteral("A newer Tavern is needed for this game version; its releases page has it. "
                              "(Building Tavern from source: stubs/build --game DIR --out OUT, then "
                              "'tavern install --game-dir DIR --stand-ins OUT'.)");
    case LaunchError::DllmapMissing:
        return QStringLiteral("Run 'tavern verify --game-dir DIR'; its repair writes the dllmap lines into Mono's config again.");
    case LaunchError::ClientConfigMissing:
    case LaunchError::ClientConfigInvalid:
        return QStringLiteral("Write client.config again for your region and language.");
    case LaunchError::TokenMissing:
        return QStringLiteral("Log in to Battle.net first.");
    case LaunchError::InvalidSetting:
        return QStringLiteral("Correct the launch setting.");
    case LaunchError::PrefixNotFound:
        return QStringLiteral("Install the program the command prefix names, or remove the prefix.");
    case LaunchError::FileError:
        return QStringLiteral("Check the path's permissions and free space.");
    case LaunchError::StartFailed:
        return QStringLiteral("Check that the game's executable is there and executable.");
    case LaunchError::GameRunning:
        return QStringLiteral("Close the game first, then try again.");
    case LaunchError::InstallRunning:
        return QStringLiteral("Wait until the install, update or repair has finished (or stop it with Ctrl+C), then try again.");
    case LaunchError::SelfTestRunning:
        return QStringLiteral("Wait until the self-test has finished (it stops by itself within its timeout), then try again.");
    }
    return {};
}

LaunchFailure makeLaunchFailure(LaunchError kind, QString message, QString action)
{
    if (action.isEmpty())
        action = defaultActionFor(kind);
    return LaunchFailure{kind, std::move(message), std::move(action)};
}

} // namespace tavern::launch
