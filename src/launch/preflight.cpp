// SPDX-License-Identifier: GPL-3.0-or-later
// See preflight.h for the sources.

#include "preflight.h"

#include "atomicfile.h"
#include "clientconfig.h"
#include "ensureplayer.h"
#include "keyvaluelines.h"
#include "md5.h"
#include "monoconfig.h"
#include "playerextract.h"
#include "playerfiles.h"
#include "standins.h"
#include "tokenfile.h"
#include "tokenplace.h"
#include "unityversion.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

#include <sys/stat.h>

namespace tavern::launch {

namespace {

// The player check of ensureplayer.cpp, with one difference: Mono's config
// is compared after removing the stand-in block, which Tavern itself adds
// (standins.h). The other five files must match the marker exactly.
LaunchStatus checkPlayerFiles(const QString &gameDir, const unity::InstalledPlayer &installed)
{
    if (installed.files.size() != unity::playerFiles.size())
        return makeLaunchFailure(LaunchError::PlayerChanged,
                                 QStringLiteral("the player marker lists %1 files, not %2").arg(installed.files.size()).arg(unity::playerFiles.size()));
    // Each of the six exactly once (review N6): a marker that names one
    // twice at the cost of another would leave that other unchecked.
    for (const unity::PlayerFile &expected : unity::playerFiles) {
        qsizetype times = 0;
        for (const unity::ExtractedFile &file : installed.files)
            times += file.target == QLatin1String(expected.target) ? 1 : 0;
        if (times != 1)
            return makeLaunchFailure(LaunchError::PlayerChanged,
                                     QStringLiteral("the player marker lists %1 %2 times, not once").arg(QLatin1String(expected.target)).arg(times));
    }
    for (const unity::ExtractedFile &file : installed.files) {
        const QString path = QDir(gameDir).filePath(file.target);
        struct stat status {};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            return makeLaunchFailure(LaunchError::PlayerMissing, QStringLiteral("the Unity player file %1 is missing").arg(file.target));
        if (!S_ISREG(status.st_mode))
            return makeLaunchFailure(LaunchError::PlayerChanged, QStringLiteral("%1 is not a regular file").arg(file.target));
        if ((quint32(status.st_mode) & 07777) != file.mode)
            return makeLaunchFailure(LaunchError::PlayerChanged, QStringLiteral("%1 has mode %2, Tavern installed %3")
                                                                     .arg(file.target)
                                                                     .arg(quint32(status.st_mode) & 07777, 4, 8, QLatin1Char('0'))
                                                                     .arg(file.mode, 4, 8, QLatin1Char('0')));
        Md5 actual{};
        qint64 size = status.st_size;
        if (file.target == QLatin1String(monoConfigPath)) {
            // The marker holds the package's config; a marker written before
            // that rule holds the config with the block (ensureplayer.h).
            auto text = game::readSmallFile(path, 1024 * 1024);
            if (!text)
                return makeLaunchFailure(LaunchError::FileError, text.failure().message);
            actual = md5Of(text.value());
            if (size != file.size || actual != file.md5) {
                const auto original = unity::withoutDllmapBlock(text.value());
                if (!original)
                    return makeLaunchFailure(LaunchError::DllmapMissing,
                                             QStringLiteral("%1 has a stand-in block without its end marker").arg(file.target));
                actual = md5Of(*original);
                size = original->size();
            }
        } else {
            if (size != file.size)
                return makeLaunchFailure(LaunchError::PlayerChanged,
                                         QStringLiteral("%1 has %2 bytes, Tavern installed %3").arg(file.target).arg(size).arg(file.size));
            auto md5 = unity::md5OfFile(path);
            if (!md5)
                return makeLaunchFailure(LaunchError::FileError, md5.error().message);
            actual = *md5;
        }
        if (size != file.size || actual != file.md5)
            return makeLaunchFailure(LaunchError::PlayerChanged, QStringLiteral("%1 has changed (MD5 %2, Tavern installed %3)")
                                                                     .arg(file.target, toHex(actual), toHex(file.md5)));
    }
    return {};
}

void add(PreflightReport &report, const LaunchStatus &status)
{
    if (!status)
        report.problems.push_back(status.failure());
}

LaunchStatus checkPlayer(const QString &gameDir, PreflightReport &report)
{
    auto installed = unity::readPlayerMarker(gameDir);
    if (!installed) {
        return makeLaunchFailure(LaunchError::PlayerMissing,
                                 installed.error().kind == ErrorKind::NotFound
                                     ? QStringLiteral("no Unity player installed by Tavern (%1 is missing)").arg(QLatin1String(unity::playerMarkerName))
                                     : QStringLiteral("the Unity player marker is unreadable: %1").arg(installed.error().message));
    }
    report.playerVersion = installed->version;
    if (installed->version != report.unityVersion)
        return makeLaunchFailure(LaunchError::PlayerVersionMismatch,
                                 QStringLiteral("the game's data needs Unity %1, the installed player is %2")
                                     .arg(report.unityVersion, installed->version));
    return checkPlayerFiles(gameDir, *installed);
}

LaunchStatus checkClientConfig(const QString &gameDir, PreflightReport &report)
{
    const QString path = game::clientConfigPath(gameDir);
    auto text = game::readSmallFile(path, game::maxClientConfigSize);
    if (!text) {
        if (text.failure().kind == game::GameError::NotFound)
            return makeLaunchFailure(LaunchError::ClientConfigMissing,
                                     QStringLiteral("there is no client.config in %1; without it the game never connects to Battle.net").arg(gameDir));
        return makeLaunchFailure(LaunchError::ClientConfigInvalid, text.failure().message);
    }
    // The installed region and locale, from the installer's state
    // (.tavern/install.json, src/install/installstate.h; read for these two
    // fields only). A game directory without it is checked against what
    // the game knows.
    std::optional<game::Region> region;
    QString locale;
    if (auto state = game::readSmallFile(QDir(gameDir).filePath(QStringLiteral(".tavern/install.json")), qint64(64) << 20)) {
        const QJsonObject object = QJsonDocument::fromJson(state.value()).object();
        region = game::regionFromName(object.value(QLatin1String("region")).toString());
        locale = object.value(QLatin1String("locale")).toString();
        if (!region || !game::knownLocales().contains(locale)) {
            region.reset();
            locale.clear();
        }
    }
    QString host;
    const QString problem = game::clientConfigProblem(text.value(), region, locale, &host);
    report.battleNetHost = host;
    if (!problem.isEmpty())
        return makeLaunchFailure(LaunchError::ClientConfigInvalid,
                                 QStringLiteral("%1 does not hold the entries Tavern writes%2: %3")
                                     .arg(path,
                                          region ? QStringLiteral(" for %1 and %2").arg(game::nameOf(*region), locale) : QString(),
                                          problem),
                                 QStringLiteral("Verify the install; it writes Tavern's entries again and keeps your own."));
    return {};
}

} // namespace

PreflightReport checkLaunchable(const QString &gameDirectory, LaunchPurpose purpose, PreflightMode mode)
{
    PreflightReport report;
    report.gameDirectory = QDir::cleanPath(gameDirectory);
    const QString &gameDir = report.gameDirectory;

    auto version = unity::requiredUnityVersion(gameDir);
    if (!version) {
        const bool missing = version.error().kind == ErrorKind::NotFound;
        report.problems.push_back(makeLaunchFailure(missing ? LaunchError::GameDataMissing : LaunchError::GameDataCorrupt,
                                                    missing ? QStringLiteral("%1 holds no game data: %2").arg(gameDir, version.error().message)
                                                            : QStringLiteral("the game's data is unreadable: %1").arg(version.error().message)));
        return report;
    }
    report.unityVersion = *version;

    add(report, checkPlayer(gameDir, report));

    auto standIns = readStandInMarker(gameDir);
    if (!standIns) {
        report.problems.push_back(standIns.failure());
    } else {
        report.standIns = static_cast<int>(standIns->libraries.size());
        for (const DefaultAnswer &answer : standIns->defaults)
            report.answeredByDefault.append(answer.module + QLatin1String(": ") + answer.function);
        for (const Unanswered &left : standIns->unanswered)
            report.withoutDefault.append(QStringLiteral("%1: %2 (%3)").arg(left.module, left.function, left.reason));
        auto imports = readManagedDirectory(QDir(gameDir).filePath(QLatin1String(managedDir)));
        if (!imports) {
            report.problems.push_back(makeLaunchFailure(LaunchError::GameDataCorrupt,
                                                        QStringLiteral("reading the game's native imports: %1").arg(imports.error().message),
                                                        QStringLiteral("Verify the install; the DLL it names is damaged.")));
        } else {
            for (const AssemblyImports &assembly : *imports)
                report.nativeImports += static_cast<int>(assembly.imports.size());
            add(report, checkStandIns(gameDir, *standIns, *imports));
        }
        add(report, checkDllmap(gameDir, *standIns));
    }

    add(report, checkClientConfig(gameDir, report));

    // Saved is not enough: the game reads <game>/token. Tavern's own link, when it went missing, is put back (Repair
    // only); anything else at that name is reported, for every purpose, and
    // left alone.
    const auto reach = mode == PreflightMode::Repair ? game::ensureTokenReachable(gameDir) : game::inspectTokenReach(gameDir);
    report.tokenPresent = reach && reach.value() != game::TokenReach::None;
    report.tokenLinkMissing = reach && reach.value() == game::TokenReach::LinkMissing;
    if (!reach)
        report.problems.push_back(makeLaunchFailure(LaunchError::TokenMissing,
                                                    QStringLiteral("the saved login cannot reach the game: %1").arg(reach.failure().message),
                                                    QStringLiteral("Move that entry out of the game directory, then log in again.")));
    else if (purpose == LaunchPurpose::Play && !report.tokenPresent)
        report.problems.push_back(makeLaunchFailure(LaunchError::TokenMissing,
                                                    QStringLiteral("there is no login token in %1; the game would stop at the login").arg(gameDir)));
    return report;
}

} // namespace tavern::launch
