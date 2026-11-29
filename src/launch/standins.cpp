// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-6 F3, F5, F6, decision-9 and stubs/stubgen.py's
// manifest format; see standins.h.

#include "standins.h"

#include "atomicfile.h"
#include "elfexports.h"
#include "md5.h"
#include "ensureplayer.h"
#include "monoconfig.h"
#include "playerextract.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <span>

#include <sys/stat.h>

namespace tavern::launch {

namespace {

constexpr qint64 maxManifestBytes = 16 * 1024 * 1024;
constexpr qint64 maxLibraryBytes = 64 * 1024 * 1024;
constexpr qint64 maxConfigBytes = 1024 * 1024;
constexpr int markerFormat = 1;

QString pluginPath(const QString &gameDir, const QString &file)
{
    return QDir(gameDir).filePath(QLatin1String(pluginsDir) + QLatin1Char('/') + file);
}

// Library file names go into a path, so only plain lib<name>.so names are
// accepted: no separators, no "..".
bool isLibraryFileName(const QString &name)
{
    static const QRegularExpression pattern(QStringLiteral("^lib[A-Za-z0-9_+.-]+\\.so$"));
    return pattern.match(name).hasMatch() && !name.contains(QLatin1String(".."));
}

QString xmlAttribute(const QString &text)
{
    QString out = text;
    out.replace(QLatin1Char('&'), QLatin1String("&amp;"));
    out.replace(QLatin1Char('"'), QLatin1String("&quot;"));
    out.replace(QLatin1Char('<'), QLatin1String("&lt;"));
    out.replace(QLatin1Char('>'), QLatin1String("&gt;"));
    return out;
}

LaunchFailure fileFailure(const QString &message)
{
    return makeLaunchFailure(LaunchError::FileError, message);
}

LaunchResult<QByteArray> readFile(const QString &path, qint64 limit, LaunchError missingKind)
{
    auto read = game::readSmallFile(path, limit);
    if (read)
        return std::move(read).value();
    if (read.failure().kind == game::GameError::NotFound)
        return makeLaunchFailure(missingKind, QStringLiteral("%1 does not exist").arg(path));
    return fileFailure(read.failure().message);
}

LaunchStatus writeFile(const QString &path, QByteArrayView bytes, mode_t mode)
{
    const auto span = std::span(reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<std::size_t>(bytes.size()));
    if (auto written = game::writeFileAtomically(path, span, mode); !written)
        return fileFailure(written.failure().message);
    return {};
}

QStringList stringList(const QJsonValue &value, bool *ok)
{
    QStringList out;
    if (!value.isArray()) {
        *ok = false;
        return out;
    }
    for (const QJsonValue &item : value.toArray()) {
        if (!item.isString() || item.toString().isEmpty()) {
            *ok = false;
            return out;
        }
        out.append(item.toString());
    }
    return out;
}

QString dllmapLine(const QString &module, const QString &target)
{
    return QStringLiteral("<dllmap dll=\"%1\" target=\"%2\" os=\"!windows\"/>").arg(xmlAttribute(module), xmlAttribute(target));
}

QJsonObject markerJson(const StandInSet &set)
{
    QJsonArray libraries;
    for (const StandInLibrary &library : set.libraries)
        libraries.append(QJsonObject{{QStringLiteral("name"), library.name},
                                     {QStringLiteral("file"), library.file},
                                     {QStringLiteral("size"), library.size},
                                     {QStringLiteral("md5"), library.md5},
                                     {QStringLiteral("modules"), QJsonArray::fromStringList(library.modules)}});
    QStringList skipped(set.notStubbed.begin(), set.notStubbed.end());
    skipped.sort();
    return QJsonObject{{QStringLiteral("format"), markerFormat},
                       {QStringLiteral("libraries"), libraries},
                       {QStringLiteral("not_stubbed"), QJsonArray::fromStringList(skipped)},
                       {QStringLiteral("dllmap"), QJsonArray::fromStringList(set.dllmapLines)}};
}

LaunchResult<std::vector<QSet<QString>>> exportsOf(const std::vector<QString> &paths)
{
    std::vector<QSet<QString>> out;
    for (const QString &path : paths) {
        auto exports = readElfExportsOfFile(path);
        if (!exports)
            return makeLaunchFailure(LaunchError::StandInChanged,
                                     QStringLiteral("cannot read the exports of %1: %2").arg(path, exports.error().message));
        out.push_back(std::move(exports).value());
    }
    return out;
}

LaunchResult<std::vector<AssemblyImports>> gameImports(const QString &gameDir)
{
    auto imports = readManagedDirectory(QDir(gameDir).filePath(QLatin1String(managedDir)));
    if (imports)
        return std::move(imports).value();
    const LaunchError kind = imports.error().kind == ErrorKind::NotFound ? LaunchError::GameDataMissing
                                                                         : LaunchError::GameDataCorrupt;
    return makeLaunchFailure(kind, QStringLiteral("reading the game's native imports: %1").arg(imports.error().message));
}

} // namespace

QString Coverage::describe(int limit) const
{
    QStringList parts;
    auto add = [&](const QString &label, const QStringList &items) {
        if (items.isEmpty())
            return;
        QStringList shown = items.mid(0, limit);
        QString text = label + shown.join(QLatin1String(", "));
        if (items.size() > limit)
            text += QStringLiteral(" and %1 more").arg(items.size() - limit);
        parts.append(text);
    };
    add(QStringLiteral("modules without a stand-in: "), unknownModules);
    add(QStringLiteral("functions the stand-ins do not export: "), missingFunctions);
    return parts.join(QLatin1String("; "));
}

Coverage coverageOf(const std::vector<AssemblyImports> &imports, const StandInSet &set,
                    const std::vector<QSet<QString>> &exports)
{
    QHash<QString, std::size_t> byModule;
    for (std::size_t i = 0; i < set.libraries.size(); ++i)
        for (const QString &module : set.libraries[i].modules)
            byModule.insert(module, i);
    QSet<QString> unknown, missing;
    for (const AssemblyImports &assembly : imports) {
        for (const NativeImport &import : assembly.imports) {
            const auto found = byModule.constFind(import.module);
            if (found == byModule.constEnd()) {
                if (!set.notStubbed.contains(import.module))
                    unknown.insert(import.module);
                continue;
            }
            if (*found >= exports.size() || !exports[*found].contains(import.entryPoint))
                missing.insert(import.module + QLatin1String(": ") + import.entryPoint);
        }
    }
    Coverage coverage{QStringList(unknown.begin(), unknown.end()), QStringList(missing.begin(), missing.end())};
    coverage.unknownModules.sort();
    coverage.missingFunctions.sort();
    return coverage;
}

LaunchResult<StandInSet> readBuiltStandIns(const QString &builtDir)
{
    const QString manifestPath = QDir(builtDir).filePath(QStringLiteral("manifest.json"));
    auto bytes = readFile(manifestPath, maxManifestBytes, LaunchError::StandInMissing);
    if (!bytes)
        return LaunchFailure{bytes.failure().kind, bytes.failure().message,
                             QStringLiteral("Build the stand-ins first: stubs/build --game DIR.")};
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(*bytes, &parseError);
    const QJsonObject root = document.object();
    const QJsonValue libraries = root.value(QStringLiteral("libraries"));
    const QJsonValue skipped = root.value(QStringLiteral("not_stubbed"));
    if (parseError.error != QJsonParseError::NoError || !libraries.isObject() || !skipped.isObject())
        return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1 is not a stand-in manifest").arg(manifestPath),
                                 QStringLiteral("Build the stand-ins again: stubs/build --game DIR."));

    StandInSet set;
    const QJsonObject table = libraries.toObject();
    QStringList names = table.keys();
    names.sort();  // stubgen.py writes the dllmap lines in this order
    for (const QString &name : names) {
        const QJsonObject library = table.value(name).toObject();
        bool ok = true;
        const QString target = library.value(QStringLiteral("target")).toString();
        const QString file = library.value(QStringLiteral("file")).toString();
        const QStringList modules = stringList(library.value(QStringLiteral("modules")), &ok);
        const QStringList mapped = stringList(library.value(QStringLiteral("dllmap")), &ok);
        if (!ok || target.isEmpty() || modules.isEmpty() || !isLibraryFileName(file))
            return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1: library %2 is malformed").arg(manifestPath, name));
        const QString built = QDir(builtDir).filePath(QStringLiteral("lib/") + file);
        QFileInfo info(built);
        if (!info.isFile())
            return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1 was not built").arg(built),
                                     QStringLiteral("Build the stand-ins again: stubs/build --game DIR."));
        auto md5 = unity::md5OfFile(built);
        if (!md5)
            return fileFailure(md5.error().message);
        set.libraries.push_back(StandInLibrary{name, file, info.size(), toHex(*md5), modules});
        for (const QString &module : mapped)
            set.dllmapLines.append(dllmapLine(module, target));
    }
    const QJsonObject notStubbed = skipped.toObject();
    for (auto it = notStubbed.begin(); it != notStubbed.end(); ++it)
        set.notStubbed.insert(it.key());
    return set;
}

LaunchResult<StandInSet> readStandInMarker(const QString &gameDir)
{
    const QString path = QDir(gameDir).filePath(QLatin1String(standInMarkerName));
    auto bytes = readFile(path, maxManifestBytes, LaunchError::StandInMissing);
    if (!bytes)
        return makeLaunchFailure(bytes.failure().kind,
                                 bytes.failure().kind == LaunchError::StandInMissing
                                     ? QStringLiteral("no stand-ins installed by Tavern (%1 is missing)").arg(standInMarkerName)
                                     : bytes.failure().message);
    QJsonParseError parseError{};
    const QJsonObject root = QJsonDocument::fromJson(*bytes, &parseError).object();
    bool ok = parseError.error == QJsonParseError::NoError && root.value(QStringLiteral("format")).toInt() == markerFormat;
    StandInSet set;
    for (const QJsonValue &value : root.value(QStringLiteral("libraries")).toArray()) {
        const QJsonObject library = value.toObject();
        StandInLibrary entry;
        entry.name = library.value(QStringLiteral("name")).toString();
        entry.file = library.value(QStringLiteral("file")).toString();
        entry.size = library.value(QStringLiteral("size")).toInteger(-1);
        entry.md5 = library.value(QStringLiteral("md5")).toString();
        entry.modules = stringList(library.value(QStringLiteral("modules")), &ok);
        ok = ok && isLibraryFileName(entry.file) && entry.size >= 0 && md5FromHex(entry.md5).has_value();
        set.libraries.push_back(std::move(entry));
    }
    for (const QString &module : stringList(root.value(QStringLiteral("not_stubbed")), &ok))
        set.notStubbed.insert(module);
    set.dllmapLines = stringList(root.value(QStringLiteral("dllmap")), &ok);
    if (!ok || set.libraries.empty())
        return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1 is unreadable").arg(path));
    return set;
}

LaunchResult<StandInInstallReport> installStandIns(const QString &builtDir, const QString &gameDir)
{
    auto built = readBuiltStandIns(builtDir);
    if (!built)
        return built.failure();
    const QString configPath = QDir(gameDir).filePath(QLatin1String(monoConfigPath));
    if (!QFileInfo(configPath).isFile())
        return makeLaunchFailure(LaunchError::PlayerMissing,
                                 QStringLiteral("%1 has no Unity player (%2 is missing)").arg(gameDir, QLatin1String(monoConfigPath)),
                                 QStringLiteral("Install the game and the Unity player first."));

    // Refuse a set that would leave the game short before touching anything.
    auto imports = gameImports(gameDir);
    if (!imports)
        return imports.failure();
    std::vector<QString> builtPaths;
    for (const StandInLibrary &library : built->libraries)
        builtPaths.push_back(QDir(builtDir).filePath(QStringLiteral("lib/") + library.file));
    auto exports = exportsOf(builtPaths);
    if (!exports)
        return exports.failure();
    const Coverage coverage = coverageOf(*imports, *built, *exports);
    if (!coverage.complete())
        return makeLaunchFailure(LaunchError::StandInsOutdated,
                                 QStringLiteral("the built stand-ins in %1 do not cover this game: %2").arg(builtDir, coverage.describe()));

    auto config = readFile(configPath, maxConfigBytes, LaunchError::PlayerMissing);
    if (!config)
        return config.failure();
    const auto updated = unity::withDllmapBlock(*config, built->dllmapLines);
    if (!updated)
        return makeLaunchFailure(LaunchError::PlayerChanged, QStringLiteral("%1 has no <configuration> element").arg(configPath));
    struct stat configStat {};
    if (::stat(QFile::encodeName(configPath).constData(), &configStat) != 0)
        return fileFailure(QStringLiteral("%1: cannot stat").arg(configPath));

    StandInInstallReport report;
    report.installed = *built;
    for (const AssemblyImports &assembly : *imports)
        report.importCount += static_cast<int>(assembly.imports.size());

    // What is already in place stays as it is (same inodes): a library with
    // the built bytes and mode 0755, the config with this block, a record
    // with these bytes.
    const QString markerPath = QDir(gameDir).filePath(QLatin1String(standInMarkerName));
    const QByteArray marker = QJsonDocument(markerJson(*built)).toJson(QJsonDocument::Indented);
    std::vector<std::size_t> toWrite;
    for (std::size_t i = 0; i < built->libraries.size(); ++i) {
        const QString path = pluginPath(gameDir, built->libraries[i].file);
        struct stat status {};
        bool same = ::lstat(QFile::encodeName(path).constData(), &status) == 0 && S_ISREG(status.st_mode)
                    && status.st_size == built->libraries[i].size && (status.st_mode & 07777) == 0755;
        if (same) {
            const auto md5 = unity::md5OfFile(path);
            same = md5 && toHex(*md5) == built->libraries[i].md5;
        }
        if (!same)
            toWrite.push_back(i);
    }
    auto previous = readStandInMarker(gameDir);
    QStringList dropped;
    if (previous)
        for (const StandInLibrary &old : previous->libraries) {
            const bool kept = std::any_of(built->libraries.begin(), built->libraries.end(),
                                          [&](const StandInLibrary &library) { return library.file == old.file; });
            if (!kept && QFileInfo::exists(pluginPath(gameDir, old.file)))
                dropped.append(old.file);
        }
    const auto currentMarker = game::readSmallFile(markerPath, maxManifestBytes);
    bool markerSame = currentMarker && QByteArrayView(currentMarker.value()) == QByteArrayView(marker);
    const bool configSame = *updated == *config;

    if (!toWrite.empty() || !dropped.isEmpty() || !configSame || !markerSame) {
        // 1. No marker while the set is incomplete.
        if (QFileInfo::exists(markerPath) && !QFile::remove(markerPath))
            return fileFailure(QStringLiteral("cannot remove %1").arg(markerPath));
        markerSame = false;

        // 2. Libraries of the previous set that the new one drops.
        for (const QString &file : std::as_const(dropped)) {
            if (!QFile::remove(pluginPath(gameDir, file)))
                return fileFailure(QStringLiteral("cannot remove %1").arg(pluginPath(gameDir, file)));
            report.removed.append(file);
        }

        // 3. The libraries.
        const QString plugins = QDir(gameDir).filePath(QLatin1String(pluginsDir));
        if (!QDir().mkpath(plugins))
            return fileFailure(QStringLiteral("cannot create %1").arg(plugins));
        for (const std::size_t i : toWrite) {
            auto bytes = readFile(builtPaths[i], maxLibraryBytes, LaunchError::StandInMissing);
            if (!bytes)
                return bytes.failure();
            if (toHex(md5Of(*bytes)) != built->libraries[i].md5)
                return makeLaunchFailure(LaunchError::StandInChanged, QStringLiteral("%1 changed while installing").arg(builtPaths[i]));
            if (auto written = writeFile(pluginPath(gameDir, built->libraries[i].file), *bytes, 0755); !written)
                return written.failure();
        }

        // 4. The dllmap block, keeping the config's mode.
        if (!configSame)
            if (auto written = writeFile(configPath, *updated, configStat.st_mode & 07777); !written)
                return written.failure();
    }

    // The Unity player's marker records the config without the block
    // (ensureplayer.h), so ensurePlayer keeps the player and never wipes or
    // re-downloads it for the block's sake (draft-9). A marker of the
    // earlier rule (the config with a block) is brought to this rule.
    const QString playerMarker = QDir(gameDir).filePath(QLatin1String(unity::playerMarkerName));
    if (QFileInfo::exists(playerMarker)) {
        const auto installed = unity::readPlayerMarker(gameDir);
        const auto original = unity::withoutDllmapBlock(*updated);
        bool current = false;
        if (installed && original)
            for (const unity::ExtractedFile &file : installed->files)
                current = current || (file.target == QLatin1String(monoConfigPath) && file.size == original->size() && file.md5 == md5Of(*original));
        if (!current)
            if (auto refreshed = unity::refreshPlayerMarker(gameDir, QLatin1String(monoConfigPath)); !refreshed)
                return fileFailure(QStringLiteral("recording Mono's config in the player marker: %1").arg(refreshed.error().message));
    }

    // 5. The marker, last.
    if (!markerSame)
        if (auto written = writeFile(markerPath, marker, 0644); !written)
            return written.failure();
    return report;
}

LaunchStatus checkStandIns(const QString &gameDir, const StandInSet &installed, const std::vector<AssemblyImports> &imports)
{
    std::vector<QString> paths;
    for (const StandInLibrary &library : installed.libraries) {
        const QString path = pluginPath(gameDir, library.file);
        struct stat status {};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            return makeLaunchFailure(LaunchError::StandInMissing,
                                     QStringLiteral("the stand-in %1/%2 (for %3) is missing")
                                         .arg(QLatin1String(pluginsDir), library.file, library.modules.join(QLatin1String(", "))));
        if (!S_ISREG(status.st_mode))
            return makeLaunchFailure(LaunchError::StandInChanged,
                                     QStringLiteral("the stand-in %1/%2 is not a regular file").arg(QLatin1String(pluginsDir), library.file));
        if (status.st_size != library.size)
            return makeLaunchFailure(LaunchError::StandInChanged, QStringLiteral("the stand-in %1/%2 has %3 bytes, Tavern installed %4")
                                                                      .arg(QLatin1String(pluginsDir), library.file)
                                                                      .arg(status.st_size)
                                                                      .arg(library.size));
        auto md5 = unity::md5OfFile(path);
        if (!md5)
            return fileFailure(md5.error().message);
        if (toHex(*md5) != library.md5)
            return makeLaunchFailure(LaunchError::StandInChanged, QStringLiteral("the stand-in %1/%2 has changed (MD5 %3, Tavern installed %4)")
                                                                      .arg(QLatin1String(pluginsDir), library.file, toHex(*md5), library.md5));
        paths.push_back(path);
    }
    auto exports = exportsOf(paths);
    if (!exports)
        return exports.failure();
    const Coverage coverage = coverageOf(imports, installed, *exports);
    if (!coverage.complete())
        return makeLaunchFailure(LaunchError::StandInsOutdated,
                                 QStringLiteral("the game imports what the installed stand-ins lack: %1").arg(coverage.describe()));
    return {};
}

LaunchStatus checkDllmap(const QString &gameDir, const StandInSet &installed)
{
    const QString path = QDir(gameDir).filePath(QLatin1String(monoConfigPath));
    auto config = readFile(path, maxConfigBytes, LaunchError::PlayerMissing);
    if (!config)
        return config.failure();
    const auto lines = unity::dllmapBlockLines(*config);
    if (!lines)
        return makeLaunchFailure(LaunchError::DllmapMissing,
                                 QStringLiteral("%1 has no stand-in dllmap block, so Mono cannot find the stand-ins for the game's macOS library paths")
                                     .arg(QLatin1String(monoConfigPath)));
    if (*lines != installed.dllmapLines) {
        QStringList absent;
        for (const QString &line : installed.dllmapLines)
            if (!lines->contains(line))
                absent.append(line);
        return makeLaunchFailure(LaunchError::DllmapMissing,
                                 QStringLiteral("the dllmap block in %1 differs from the installed stand-ins%2")
                                     .arg(QLatin1String(monoConfigPath),
                                          absent.isEmpty() ? QString() : QStringLiteral("; missing: ") + absent.join(QLatin1String(" "))));
    }
    return {};
}

} // namespace tavern::launch
