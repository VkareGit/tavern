#include "standins.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include "filetree.h"
#include "installlayout.h"

namespace tavern::install {

namespace {

constexpr qint64 maxSmallFile = qint64(16) << 20;

Result<QByteArray> readSmall(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::NotFound, QStringLiteral("stand-ins: cannot read %1: %2").arg(path, file.errorString()));
    if (file.size() > maxSmallFile)
        return makeError(ErrorKind::TooLarge, QStringLiteral("stand-ins: %1 is larger than %2 bytes").arg(path).arg(maxSmallFile));
    return file.read(maxSmallFile);
}

// Python's read_text() reads with universal newlines.
QString universalNewlines(const QByteArray &bytes)
{
    QString text = QString::fromUtf8(bytes);
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(u'\r', u'\n');
    return text;
}

bool sameBytes(const QString &path, const QString &other)
{
    const FileStat a = statPath(path), b = statPath(other);
    if (!a.regular || !b.regular || a.size != b.size)
        return false;
    const auto left = md5OfFile(path), right = md5OfFile(other);
    return left && right && *left == *right;
}

} // namespace

Result<QByteArray> withDllmapBlock(const QByteArray &config, const QStringList &dllmapLines)
{
    QString text = universalNewlines(config);
    static const QRegularExpression oldBlock(QStringLiteral("\\n?[ \\t]*") + QRegularExpression::escape(QLatin1String(dllmapBegin))
                                                 + QStringLiteral(".*?") + QRegularExpression::escape(QLatin1String(dllmapEnd))
                                                 + QStringLiteral("[ \\t]*"),
                                             QRegularExpression::DotMatchesEverythingOption);
    text.remove(oldBlock);
    static const QRegularExpression opening(QStringLiteral("<configuration\\b[^>]*>"));
    const QRegularExpressionMatch match = opening.match(text);
    if (!match.hasMatch())
        return makeError(ErrorKind::Malformed, QStringLiteral("stand-ins: Mono's config has no <configuration> element"));
    QStringList block{u'\t' + QLatin1String(dllmapBegin)};
    for (const QString &line : dllmapLines)
        block.append(u'\t' + line);
    block.append(u'\t' + QLatin1String(dllmapEnd));
    text.insert(match.capturedEnd(), u'\n' + block.join(u'\n'));
    return text.toUtf8();
}

Result<StandInReport> installStandIns(const QString &builtDir, const QString &gameDir)
{
    const auto manifestBytes = readSmall(builtDir + QLatin1String("/manifest.json"));
    if (!manifestBytes)
        return manifestBytes.error();
    QJsonParseError parseError{};
    const QJsonObject manifest = QJsonDocument::fromJson(*manifestBytes, &parseError).object();
    if (parseError.error != QJsonParseError::NoError)
        return makeError(ErrorKind::Malformed, QStringLiteral("stand-ins: %1/manifest.json is not JSON").arg(builtDir));
    const QJsonObject libraries = manifest.value(QLatin1String("libraries")).toObject();
    if (libraries.isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("stand-ins: %1/manifest.json lists no library").arg(builtDir));

    const QString config = gameDir + u'/' + QLatin1String(monoConfigPath);
    const FileStat configStat = statPath(config);
    if (!configStat.regular)
        return makeError(ErrorKind::NotFound, QStringLiteral("stand-ins: %1 is missing (the Unity player comes first)").arg(config));

    StandInReport report;
    const QString plugins = gameDir + u'/' + QLatin1String(pluginsDirectory);
    if (const Status made = makeDirectories(plugins); !made)
        return made.error();
    for (auto it = libraries.constBegin(); it != libraries.constEnd(); ++it) {
        const QString file = it.value().toObject().value(QLatin1String("file")).toString();
        if (file.isEmpty() || file.contains(u'/') || !isSafeRelativePath(file))
            return makeError(ErrorKind::Malformed, QStringLiteral("stand-ins: library %1 has no usable file name").arg(it.key()));
        const QString from = builtDir + QLatin1String("/lib/") + file;
        const QString to = plugins + u'/' + file;
        if (!statPath(from).regular)
            return makeError(ErrorKind::NotFound, QStringLiteral("stand-ins: %1 is not built").arg(from));
        // Unchanged bytes and mode: nothing to write.
        if (!sameBytes(from, to) || statPath(to).mode != 0755) {
            const auto copied = copyFile(from, to, 0755);
            if (!copied)
                return copied.error();
        }
        report.libraries.append(QLatin1String(pluginsDirectory) + u'/' + file);
    }
    if (const Status synced = syncDirectory(plugins); !synced)
        return synced.error();

    const auto dllmap = readSmall(builtDir + QLatin1String("/dllmap.xml"));
    if (!dllmap)
        return dllmap.error();
    QStringList lines;
    for (const QString &line : universalNewlines(*dllmap).split(u'\n'))
        if (!line.isEmpty())
            lines.append(line);
    report.dllmapLines = int(lines.size());
    const auto current = readSmall(config);
    if (!current)
        return current.error();
    const auto updated = withDllmapBlock(*current, lines);
    if (!updated)
        return updated.error();
    if (*updated != *current) {
        if (const Status written = writeFileAtomically(config, *updated, mode_t(configStat.mode)); !written)
            return written.error();
        report.configChanged = true;
    }
    return report;
}

} // namespace tavern::install
