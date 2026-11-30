// SPDX-License-Identifier: GPL-3.0-or-later
#include "installstate.h"

#include "dirhandle.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include "filetree.h"
#include "installlayout.h"

namespace tavern::install {

namespace {

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("install state: ") + message);
}

} // namespace

QString nameOf(FileOrigin origin)
{
    switch (origin) {
    case FileOrigin::Blizzard: return QStringLiteral("blizzard");
    case FileOrigin::UnityPlayer: return QStringLiteral("unity-player");
    case FileOrigin::MonoConfig: return QStringLiteral("mono-config");
    case FileOrigin::StandIn: return QStringLiteral("stand-in");
    case FileOrigin::PlayerIcon: return QStringLiteral("player-icon");
    case FileOrigin::StandInRecord: return QStringLiteral("stand-in-record");
    }
    return QStringLiteral("unknown");
}

std::optional<FileOrigin> originFromName(QStringView name)
{
    for (const FileOrigin origin : {FileOrigin::Blizzard, FileOrigin::UnityPlayer, FileOrigin::MonoConfig,
                                    FileOrigin::StandIn, FileOrigin::PlayerIcon, FileOrigin::StandInRecord})
        if (name == nameOf(origin))
            return origin;
    return std::nullopt;
}

QString stateDirectory(const QString &gameDir)
{
    return gameDir + u'/' + QLatin1String(stateDirectoryName);
}

QString statePath(const QString &gameDir)
{
    return stateDirectory(gameDir) + u'/' + QLatin1String(stateFileName);
}

QByteArray serializeState(const InstallState &state)
{
    QJsonArray files;
    for (const StateFile &file : state.files)
        files.append(QJsonArray{file.path, double(file.size), toHex(file.md5), QString::number(file.mtimeNs),
                                int(file.mode), nameOf(file.origin)});
    QJsonObject root{
        {QStringLiteral("format"), stateFormat},
        {QStringLiteral("generation"), state.generation},
        {QStringLiteral("transaction"), state.transaction},
        {QStringLiteral("installId"), state.installId},
        {QStringLiteral("product"), state.product},
        {QStringLiteral("region"), state.region},
        {QStringLiteral("locale"), state.locale},
        {QStringLiteral("version"), state.version},
        {QStringLiteral("buildId"), double(state.buildId)},
        {QStringLiteral("buildConfig"), toHex(state.buildConfig)},
        {QStringLiteral("cdnConfig"), toHex(state.cdnConfig)},
        {QStringLiteral("only"), QJsonArray::fromStringList(state.only)},
        {QStringLiteral("unityVersion"), state.unityVersion},
        {QStringLiteral("files"), files},
    };
    if (state.selectedFiles >= 0)
        root.insert(QStringLiteral("selectedFiles"), double(state.selectedFiles));
    return QJsonDocument(root).toJson(QJsonDocument::Compact) + '\n';
}

Result<InstallState> parseState(QByteArrayView bytes, bool checkRows)
{
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes.toByteArray(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return malformed(QStringLiteral("not a JSON object (%1)").arg(error.errorString()));
    const QJsonObject root = document.object();
    if (root.value(QLatin1String("format")).toInt(-1) != stateFormat)
        return makeError(ErrorKind::Unsupported, QStringLiteral("install state: format is not %1").arg(stateFormat));
    // Every field with its type: a lost or retyped one is damage, never a
    // default.
    for (const char *name : {"transaction", "product", "region", "locale", "version", "buildConfig", "cdnConfig", "unityVersion"})
        if (!root.value(QLatin1String(name)).isString())
            return malformed(QStringLiteral("the field '%1' is missing or not text").arg(QLatin1String(name)));
    for (const char *name : {"generation", "buildId"})
        if (!root.value(QLatin1String(name)).isDouble())
            return malformed(QStringLiteral("the field '%1' is missing or not a number").arg(QLatin1String(name)));
    for (const char *name : {"only", "files"})
        if (!root.value(QLatin1String(name)).isArray())
            return malformed(QStringLiteral("the field '%1' is missing or not a list").arg(QLatin1String(name)));
    if (root.contains(QLatin1String("installId")) && !root.value(QLatin1String("installId")).isString())
        return malformed(QStringLiteral("the field 'installId' is not text"));
    InstallState state;
    state.generation = root.value(QLatin1String("generation")).toInt(-1);
    state.transaction = root.value(QLatin1String("transaction")).toString();
    state.installId = root.value(QLatin1String("installId")).toString();
    state.product = root.value(QLatin1String("product")).toString();
    state.region = root.value(QLatin1String("region")).toString();
    state.locale = root.value(QLatin1String("locale")).toString();
    state.version = root.value(QLatin1String("version")).toString();
    const double buildId = root.value(QLatin1String("buildId")).toDouble(-1);
    const auto buildConfig = md5FromHex(root.value(QLatin1String("buildConfig")).toString());
    const auto cdnConfig = md5FromHex(root.value(QLatin1String("cdnConfig")).toString());
    if (state.generation < 0 || buildId < 0 || buildId > 4294967295.0 || buildId != double(quint32(buildId)) || !buildConfig || !cdnConfig)
        return malformed(QStringLiteral("generation, build id or config keys missing"));
    state.buildId = quint32(buildId);
    state.buildConfig = *buildConfig;
    state.cdnConfig = *cdnConfig;
    for (const QJsonValue &value : root.value(QLatin1String("only")).toArray()) {
        if (!value.isString())
            return malformed(QStringLiteral("an 'only' entry is not text"));
        state.only.append(value.toString());
    }
    state.unityVersion = root.value(QLatin1String("unityVersion")).toString();
    if (root.contains(QLatin1String("selectedFiles"))) {
        const QJsonValue selected = root.value(QLatin1String("selectedFiles"));
        const double count = selected.toDouble(-1);
        if (!selected.isDouble() || count < 0 || count > 1e9 || count != double(qint64(count)))
            return malformed(QStringLiteral("the field 'selectedFiles' is not a count"));
        state.selectedFiles = qint64(count);
    }
    QSet<QString> seen;
    qsizetype blizzard = 0, player = 0, monoConfig = 0, record = 0;
    for (const QJsonValue &value : root.value(QLatin1String("files")).toArray()) {
        const QJsonArray row = value.toArray();
        if (!value.isArray() || row.size() != 6)
            return malformed(QStringLiteral("a file entry does not have six fields"));
        StateFile file;
        file.path = row.at(0).toString();
        const double size = row.at(1).toDouble(-1);
        const auto md5 = md5FromHex(row.at(2).toString());
        bool timeOk = false;
        file.mtimeNs = row.at(3).toString().toLongLong(&timeOk);
        const int mode = row.at(4).toInt(-1);
        const auto origin = originFromName(row.at(5).toString());
        if (!row.at(0).isString() || !isSafeRelativePath(file.path) || !row.at(1).isDouble() || size < 0 || size > 9007199254740992.0
            || size != double(quint64(size)) || !md5 || !timeOk || !row.at(4).isDouble() || mode < 0 || mode > 07777 || !origin)
            return malformed(QStringLiteral("a broken file entry '%1'").arg(file.path.left(200)));
        if (seen.contains(file.path))
            return malformed(QStringLiteral("the file '%1' is listed twice").arg(file.path.left(200)));
        seen.insert(file.path);
        file.size = quint64(size);
        file.md5 = *md5;
        file.mode = quint32(mode);
        file.origin = *origin;
        blizzard += file.origin == FileOrigin::Blizzard ? 1 : 0;
        player += file.origin == FileOrigin::UnityPlayer ? 1 : 0;
        monoConfig += file.origin == FileOrigin::MonoConfig ? 1 : 0;
        record += file.origin == FileOrigin::StandInRecord ? 1 : 0;
        state.files.append(std::move(file));
    }
    // What the kind of install implies.
    // A list that lost rows is not an install with less to check.
    if (!checkRows)
        return state;
    if (state.selectedFiles >= 0 && blizzard != state.selectedFiles)
        return malformed(QStringLiteral("it lists %1 of the %2 files of the game its selection holds").arg(blizzard).arg(state.selectedFiles));
    if (state.selectedFiles < 0 && blizzard == 0)
        return malformed(QStringLiteral("no file of the game is listed"));
    if (!state.unityVersion.isEmpty() && (player != 5 || monoConfig != 1 || record != 1))
        return malformed(QStringLiteral("it names Unity %1 but not the player's six files and the stand-in record").arg(state.unityVersion.left(40)));
    return state;
}

Result<std::optional<InstallState>> readInstallState(const QString &gameDir, bool checkRows)
{
    const QString path = statePath(gameDir);
    const FileStat stat = statPath(path);
    if (!stat.exists)
        return std::optional<InstallState>();
    if (!stat.regular)
        return malformed(QStringLiteral("%1 is not a regular file").arg(path));
    if (qint64(stat.size) > maxStateBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("install state: %1 is larger than %2 bytes").arg(path).arg(maxStateBytes));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::Io, QStringLiteral("install state: cannot read %1: %2").arg(path, file.errorString()));
    auto state = parseState(file.read(maxStateBytes), checkRows);
    if (!state)
        return state.error().within(path);
    return std::optional<InstallState>(std::move(*state));
}

Status writeInstallState(const QString &gameDir, const InstallState &state)
{
    if (const Status made = makeDirectories(stateDirectory(gameDir)); !made)
        return made;
    return writeFileAtomically(statePath(gameDir), serializeState(state), 0644);
}

Status writeInstallStateAt(int tree, const QString &where, const InstallState &state)
{
    const QString directory = where + u'/' + QLatin1String(stateDirectoryName);
    auto made = fs::makeDirectoriesBeneath(tree, QLatin1String(stateDirectoryName), directory);
    if (!made)
        return made.error();
    return fs::writeAtomicallyAt(made->get(), stateFileName, serializeState(state), 0644,
                                 directory + u'/' + QLatin1String(stateFileName));
}

} // namespace tavern::install
