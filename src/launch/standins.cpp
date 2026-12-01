// SPDX-License-Identifier: GPL-3.0-or-later
// See standins.h for the sources.

#include "standins.h"

#include "atomicfile.h"
#include "dirhandle.h"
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
#include <QMap>
#include <QRegularExpression>

#include <algorithm>
#include <span>
#include <tuple>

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

QString defaultsFileName()
{
    return QStringLiteral("lib%1.so").arg(QLatin1String(defaultsTarget));
}

// The dllmap target of a stand-in: its file without "lib" and ".so".
QString targetOf(const StandInLibrary &library)
{
    return library.file.mid(3, library.file.size() - 6);
}

QString entryLine(const DefaultAnswer &answer)
{
    return QStringLiteral("<dllmap dll=\"%1\" os=\"!windows\"><dllentry dll=\"%2\" name=\"%3\" target=\"%4\"/></dllmap>")
        .arg(xmlAttribute(answer.module), QLatin1String(defaultsTarget), xmlAttribute(answer.function), answer.answer);
}

QString functionName(const QString &module, const QString &function)
{
    return module + QLatin1String(": ") + function;
}

// A module nobody classified that Mono could find a real library for: one
// the rest of Mono's config maps (the Unity package's own dllmap lines),
// the process itself, or a Linux or Windows library name (stubgen.py
// leaves every such name to Mono too). Everything else (a macOS path, a
// .dylib, a plug-in name like NativeApiMac) cannot load on Linux.
bool leftToMono(const QString &module, const QSet<QString> &monoMapped)
{
    for (const QString &mapped : monoMapped)
        if (mapped == module || (mapped.startsWith(QLatin1String("i:")) && mapped.mid(2).compare(module, Qt::CaseInsensitive) == 0))
            return true;
    if (module == QLatin1String("__Internal") || module.contains(QLatin1String(".so")) || module.endsWith(QLatin1String(".dll"), Qt::CaseInsensitive))
        return true;
    return module.startsWith(QLatin1String("lib")) && !module.contains(u'/') && !module.endsWith(QLatin1String(".dylib"));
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
    // The keys of each answer sort as "answer", "function", "module": the
    // defaults library finds the function after the answer's own key
    // (stubs/runtime/tavern_defaults.c).
    QJsonArray defaults, unanswered;
    for (const DefaultAnswer &answer : set.defaults)
        defaults.append(QJsonObject{{QStringLiteral("answer"), answer.answer},
                                    {QStringLiteral("function"), answer.function},
                                    {QStringLiteral("module"), answer.module},
                                    {QStringLiteral("returns"), answer.returns}});
    for (const Unanswered &left : set.unanswered)
        unanswered.append(QJsonObject{{QStringLiteral("function"), left.function},
                                      {QStringLiteral("module"), left.module},
                                      {QStringLiteral("reason"), left.reason}});
    return QJsonObject{{QStringLiteral("format"), markerFormat},
                       {QStringLiteral("libraries"), libraries},
                       {QStringLiteral("not_stubbed"), QJsonArray::fromStringList(skipped)},
                       {QStringLiteral("dllmap"), QJsonArray::fromStringList(set.dllmapLines)},
                       {QStringLiteral("defaults"), defaults},
                       {QStringLiteral("without_default"), unanswered}};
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

QString StandInSet::defaultsFile() const
{
    for (const StandInLibrary &library : libraries)
        if (library.modules.isEmpty() && library.file == defaultsFileName())
            return library.file;
    return {};
}

QSet<QString> monoMappedModules(QByteArrayView config)
{
    QSet<QString> modules;
    const auto outside = unity::withoutDllmapBlock(config);
    if (!outside)
        return modules;
    static const QRegularExpression line(QStringLiteral("<dllmap\\b[^>]*?\\bdll=\"([^\"]*)\""));
    const QString text = QString::fromUtf8(*outside);
    for (auto it = line.globalMatch(text); it.hasNext();)
        modules.insert(it.next().captured(1));
    return modules;
}

DefaultPlan planDefaults(const std::vector<AssemblyImports> &imports, const StandInSet &set,
                         const std::vector<QSet<QString>> &exports, const QSet<QString> &monoMapped)
{
    QHash<QString, std::size_t> byModule;
    std::optional<std::size_t> defaults;
    for (std::size_t i = 0; i < set.libraries.size(); ++i) {
        for (const QString &module : set.libraries[i].modules)
            byModule.insert(module, i);
        if (set.libraries[i].modules.isEmpty() && set.libraries[i].file == defaultsFileName())
            defaults = i;
    }
    // Every function the stand-ins lack, with the shapes of its overloads
    // (one entry point imported by several assemblies), sorted.
    QMap<std::pair<QString, QString>, QList<ReturnShape>> lacking;
    QMap<std::pair<QString, QString>, bool> toMono;
    for (const AssemblyImports &assembly : imports) {
        for (const NativeImport &import : assembly.imports) {
            if (set.notStubbed.contains(import.module))
                continue;
            const auto found = byModule.constFind(import.module);
            const std::pair<QString, QString> key{import.module, import.entryPoint};
            if (found != byModule.constEnd()) {
                if (*found < exports.size() && exports[*found].contains(import.entryPoint))
                    continue;
            } else if (leftToMono(import.module, monoMapped)) {
                toMono.insert(key, true);
                continue;
            }
            lacking[key].append(import.returns);
        }
    }

    DefaultPlan plan;
    for (auto it = toMono.cbegin(); it != toMono.cend(); ++it)
        plan.unanswered.push_back(Unanswered{it.key().first, it.key().second, QStringLiteral("left to Mono: it names a library Mono looks for itself")});
    for (auto it = lacking.cbegin(); it != lacking.cend(); ++it) {
        const QList<ReturnShape> &shapes = it.value();
        if (shapes.contains(ReturnShape::Struct)) {
            plan.unanswered.push_back(Unanswered{it.key().first, it.key().second, QStringLiteral("returns a struct by value")});
            continue;
        }
        if (shapes.contains(ReturnShape::Unknown)) {
            plan.unanswered.push_back(Unanswered{it.key().first, it.key().second, QStringLiteral("its return type cannot be read")});
            continue;
        }
        QStringList names;
        for (const ReturnShape shape : shapes)
            if (!names.contains(nameOf(shape)))
                names.append(nameOf(shape));
        names.sort();
        plan.answered.push_back(DefaultAnswer{it.key().first, it.key().second, names.join(u'/'), {}});
    }
    std::sort(plan.unanswered.begin(), plan.unanswered.end(), [](const Unanswered &a, const Unanswered &b) {
        return std::tie(a.module, a.function) < std::tie(b.module, b.function);
    });
    if (plan.answered.empty())
        return plan;

    const bool tooMany = plan.answered.size() > std::size_t(defaultSlots);
    for (std::size_t i = 0; i < plan.answered.size(); ++i) {
        DefaultAnswer &answer = plan.answered[i];
        answer.answer = QLatin1String(defaultsSymbol) + QString::number(i);
        if (!defaults || tooMany || *defaults >= exports.size() || !exports[*defaults].contains(answer.answer))
            plan.refused.append(functionName(answer.module, answer.function));
    }
    if (!plan.refused.isEmpty())
        return plan;
    QStringList selfModules;
    for (const DefaultAnswer &answer : plan.answered) {
        plan.entryLines.append(entryLine(answer));
        const auto found = byModule.constFind(answer.module);
        if (found == byModule.constEnd() || selfModules.contains(answer.module))
            continue;
        const QString line = dllmapLine(answer.module, targetOf(set.libraries[*found]));
        // A module that has its library line already needs none.
        if (!set.dllmapLines.contains(line))
            selfModules.append(answer.module);
    }
    selfModules.sort();
    for (const QString &module : std::as_const(selfModules))
        plan.selfLines.append(dllmapLine(module, targetOf(set.libraries[byModule.value(module)])));
    return plan;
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
    // The defaults library (stubs/runtime/tavern_defaults.c): a set built
    // before it existed has none, and then nothing gets a default.
    const QJsonValue defaults = root.value(QStringLiteral("defaults"));
    if (!defaults.isUndefined()) {
        const QJsonObject library = defaults.toObject();
        if (library.value(QStringLiteral("target")).toString() != QLatin1String(defaultsTarget)
            || library.value(QStringLiteral("file")).toString() != defaultsFileName()
            || library.value(QStringLiteral("answers")).toInt() != defaultSlots)
            return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1: the defaults library is malformed").arg(manifestPath));
        const QString built = QDir(builtDir).filePath(QStringLiteral("lib/") + defaultsFileName());
        QFileInfo info(built);
        if (!info.isFile())
            return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1 was not built").arg(built));
        auto md5 = unity::md5OfFile(built);
        if (!md5)
            return fileFailure(md5.error().message);
        set.libraries.push_back(StandInLibrary{QLatin1String(defaultsTarget), defaultsFileName(), info.size(), toHex(*md5), {}});
    }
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
    // Absent in a record written before default answers existed.
    for (const QJsonValue &value : root.value(QStringLiteral("defaults")).toArray()) {
        const QJsonObject answer = value.toObject();
        set.defaults.push_back(DefaultAnswer{answer.value(QStringLiteral("module")).toString(), answer.value(QStringLiteral("function")).toString(),
                                             answer.value(QStringLiteral("returns")).toString(), answer.value(QStringLiteral("answer")).toString()});
        ok = ok && !set.defaults.back().module.isEmpty() && !set.defaults.back().function.isEmpty()
             && set.defaults.back().answer.startsWith(QLatin1String(defaultsSymbol));
    }
    for (const QJsonValue &value : root.value(QStringLiteral("without_default")).toArray()) {
        const QJsonObject left = value.toObject();
        set.unanswered.push_back(Unanswered{left.value(QStringLiteral("module")).toString(), left.value(QStringLiteral("function")).toString(),
                                            left.value(QStringLiteral("reason")).toString()});
        ok = ok && !set.unanswered.back().module.isEmpty() && !set.unanswered.back().function.isEmpty();
    }
    if (!ok || set.libraries.empty())
        return makeLaunchFailure(LaunchError::StandInMissing, QStringLiteral("%1 is unreadable").arg(path));
    return set;
}

LaunchResult<StandInInstallReport> installStandIns(const QString &builtDir, const QString &gameDir)
{
    auto game = fs::openDirectory(gameDir);
    if (!game)
        return fileFailure(game.error().message);
    return installStandInsAt(builtDir, game->get(), gameDir);
}

namespace {

// A write through a handle as the stand-in installer reports it.
LaunchStatus written(const Status &status)
{
    if (!status)
        return fileFailure(status.error().message);
    return {};
}

// Removes the file `name` from `directory`; an absent one is fine.
LaunchStatus removeFileAt(int directory, const QByteArray &name, const QString &where)
{
    if (::unlinkat(directory, name.constData(), 0) != 0 && errno != ENOENT)
        return fileFailure(QStringLiteral("cannot remove %1: %2").arg(where, fs::errnoText(errno)));
    return {};
}

LaunchResult<StandInInstallReport> installInto(const QString &builtDir, int game, const QString &gameDir, const QString &root)
{
    auto built = readBuiltStandIns(builtDir);
    if (!built)
        return built.failure();
    const QString configPath = QDir(root).filePath(QLatin1String(monoConfigPath));
    if (!QFileInfo(configPath).isFile())
        return makeLaunchFailure(LaunchError::PlayerMissing,
                                 QStringLiteral("%1 has no Unity player (%2 is missing)").arg(gameDir, QLatin1String(monoConfigPath)),
                                 QStringLiteral("Install the game and the Unity player first."));

    // Refuse a set that would leave the game short before touching anything.
    auto imports = gameImports(root);
    if (!imports)
        return imports.failure();
    std::vector<QString> builtPaths;
    for (const StandInLibrary &library : built->libraries)
        builtPaths.push_back(QDir(builtDir).filePath(QStringLiteral("lib/") + library.file));
    auto exports = exportsOf(builtPaths);
    if (!exports)
        return exports.failure();
    auto config = readFile(configPath, maxConfigBytes, LaunchError::PlayerMissing);
    if (!config)
        return config.failure();
    const DefaultPlan plan = planDefaults(*imports, *built, *exports, monoMappedModules(*config));
    if (!plan.refused.isEmpty())
        return makeLaunchFailure(LaunchError::StandInsOutdated,
                                 QStringLiteral("the built stand-ins in %1 cannot answer what this game imports (%2): %3")
                                     .arg(builtDir,
                                          built->defaultsFile().isEmpty()            ? QStringLiteral("the set has no default answers")
                                          : plan.answered.size() > std::size_t(defaultSlots) ? QStringLiteral("more functions than its %1 default answers").arg(defaultSlots)
                                                                                     : QStringLiteral("its defaults library lacks answers"),
                                          Coverage{{}, plan.refused}.describe()));
    StandInSet installed = *built;
    installed.dllmapLines = plan.entryLines + built->dllmapLines + plan.selfLines;
    installed.defaults = plan.answered;
    installed.unanswered = plan.unanswered;
    const auto updated = unity::withDllmapBlock(*config, installed.dllmapLines);
    if (!updated)
        return makeLaunchFailure(LaunchError::PlayerChanged, QStringLiteral("%1 has no <configuration> element").arg(configPath));
    struct stat configStat {};
    if (::stat(QFile::encodeName(configPath).constData(), &configStat) != 0)
        return fileFailure(QStringLiteral("%1: cannot stat").arg(configPath));

    StandInInstallReport report;
    report.installed = installed;
    for (const AssemblyImports &assembly : *imports)
        report.importCount += static_cast<int>(assembly.imports.size());

    // What is already in place stays as it is (same inodes): a library with
    // the built bytes and mode 0755, the config with this block, a record
    // with these bytes.
    const QString markerPath = QDir(gameDir).filePath(QLatin1String(standInMarkerName));
    const QByteArray marker = QJsonDocument(markerJson(installed)).toJson(QJsonDocument::Indented);
    std::vector<std::size_t> toWrite;
    for (std::size_t i = 0; i < built->libraries.size(); ++i) {
        const QString path = pluginPath(root, built->libraries[i].file);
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
    auto previous = readStandInMarker(root);
    QStringList dropped;
    if (previous)
        for (const StandInLibrary &old : previous->libraries) {
            const bool kept = std::any_of(built->libraries.begin(), built->libraries.end(),
                                          [&](const StandInLibrary &library) { return library.file == old.file; });
            if (!kept && QFileInfo::exists(pluginPath(root, old.file)))
                dropped.append(old.file);
        }
    const auto currentMarker = game::readSmallFile(QDir(root).filePath(QLatin1String(standInMarkerName)), maxManifestBytes);
    bool markerSame = currentMarker && QByteArrayView(currentMarker.value()) == QByteArrayView(marker);
    const bool configSame = *updated == *config;

    if (!toWrite.empty() || !dropped.isEmpty() || !configSame || !markerSame) {
        // 1. No marker while the set is incomplete.
        if (auto removed = removeFileAt(game, standInMarkerName, markerPath); !removed)
            return removed.failure();
        markerSame = false;

        // 2. Libraries of the previous set that the new one drops; 3. the
        // libraries, all in Plugins/ made beneath the tree's handle.
        const QString plugins = QDir(gameDir).filePath(QLatin1String(pluginsDir));
        auto pluginsFd = fs::makeDirectoriesBeneath(game, QLatin1String(pluginsDir), plugins);
        if (!pluginsFd)
            return fileFailure(QStringLiteral("cannot create %1: %2").arg(plugins, pluginsFd.error().message));
        for (const QString &file : std::as_const(dropped)) {
            if (auto removed = removeFileAt(pluginsFd->get(), QFile::encodeName(file), pluginPath(gameDir, file)); !removed)
                return removed.failure();
            report.removed.append(file);
        }
        for (const std::size_t i : toWrite) {
            auto bytes = readFile(builtPaths[i], maxLibraryBytes, LaunchError::StandInMissing);
            if (!bytes)
                return bytes.failure();
            if (toHex(md5Of(*bytes)) != built->libraries[i].md5)
                return makeLaunchFailure(LaunchError::StandInChanged, QStringLiteral("%1 changed while installing").arg(builtPaths[i]));
            const QString file = built->libraries[i].file;
            if (auto done = written(fs::writeAtomicallyAt(pluginsFd->get(), QFile::encodeName(file), *bytes, 0755, pluginPath(gameDir, file)));
                !done)
                return done.failure();
        }

        // 4. The dllmap block, keeping the config's mode.
        if (!configSame) {
            const auto [directory, name] = fs::splitLast(QLatin1String(monoConfigPath));
            auto parent = fs::openDirectoryBeneath(game, directory, QDir(gameDir).filePath(directory));
            if (!parent)
                return fileFailure(parent.error().message);
            if (auto done = written(fs::writeAtomicallyAt(parent->get(), name, *updated, configStat.st_mode & 07777,
                                                          QDir(gameDir).filePath(QLatin1String(monoConfigPath))));
                !done)
                return done.failure();
        }
    }

    // The Unity player's marker records the config without the block
    // (ensureplayer.h), so ensurePlayer keeps the player and never wipes or
    // re-downloads it for the block's sake. A marker of the
    // earlier rule (the config with a block) is brought to this rule.
    const QString playerMarker = QDir(root).filePath(QLatin1String(unity::playerMarkerName));
    if (QFileInfo::exists(playerMarker)) {
        const auto installed = unity::readPlayerMarker(root);
        const auto original = unity::withoutDllmapBlock(*updated);
        bool current = false;
        if (installed && original)
            for (const unity::ExtractedFile &file : installed->files)
                current = current || (file.target == QLatin1String(monoConfigPath) && file.size == original->size() && file.md5 == md5Of(*original));
        if (!current)
            if (auto refreshed = unity::refreshPlayerMarkerAt(game, gameDir, QLatin1String(monoConfigPath)); !refreshed)
                return fileFailure(QStringLiteral("recording Mono's config in the player marker: %1").arg(refreshed.error().message));
    }

    // 5. The marker, last.
    if (!markerSame)
        if (auto done = written(fs::writeAtomicallyAt(game, standInMarkerName, marker, 0644, markerPath)); !done)
            return done.failure();
    return report;
}

} // namespace

LaunchResult<StandInInstallReport> installStandInsAt(const QString &builtDir, int gameFd, const QString &gameDir)
{
    // Read through the handle; the messages name the tree as the caller does.
    const QString root = fs::pinnedPath(gameFd, gameDir);
    auto result = installInto(builtDir, gameFd, gameDir, root);
    if (!result) {
        LaunchFailure failure = result.failure();
        failure.message = fs::shownAs(failure.message, root, gameDir);
        return failure;
    }
    return result;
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
    // Every import a stand-in does not export must be one the install
    // answered or left on purpose; anything else came with a change of the
    // game after the install, and a repair installs the stand-ins again.
    QSet<QString> recorded;
    for (const DefaultAnswer &answer : installed.defaults)
        recorded.insert(functionName(answer.module, answer.function));
    for (const Unanswered &left : installed.unanswered)
        recorded.insert(functionName(left.module, left.function));
    QHash<QString, std::size_t> byModule;
    for (std::size_t i = 0; i < installed.libraries.size(); ++i)
        for (const QString &module : installed.libraries[i].modules)
            byModule.insert(module, i);
    QSet<QString> unknown;
    for (const AssemblyImports &assembly : imports)
        for (const NativeImport &import : assembly.imports) {
            if (installed.notStubbed.contains(import.module))
                continue;
            const auto found = byModule.constFind(import.module);
            if (found != byModule.constEnd() && (*exports)[*found].contains(import.entryPoint))
                continue;
            const QString name = functionName(import.module, import.entryPoint);
            if (!recorded.contains(name))
                unknown.insert(name);
        }
    if (!unknown.isEmpty()) {
        QStringList names(unknown.begin(), unknown.end());
        names.sort();
        return makeLaunchFailure(LaunchError::StandInChanged,
                                 QStringLiteral("the game imports functions the installed stand-ins neither export nor answer by default "
                                                "(the game changed after the install): %1")
                                     .arg(Coverage{{}, names}.describe()));
    }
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
