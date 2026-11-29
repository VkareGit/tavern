// SPDX-License-Identifier: GPL-3.0-or-later
#include "tactsource.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <limits>

namespace tavern {

TactSource::~TactSource() = default;

RecordedSource::RecordedSource(QString directory) : m_directory(std::move(directory)) {}

Result<QByteArray> RecordedSource::readFile(const QString &name) const
{
    const QString path = QDir(m_directory).filePath(name);
    const QFileInfo info(path);
    if (!info.isFile())
        return makeError(ErrorKind::NotFound, QStringLiteral("recorded build: %1 is not in %2").arg(name, m_directory));
    if (info.size() > maxFileSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("recorded build: %1 is larger than %2 bytes").arg(path).arg(maxFileSize));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::NotFound, QStringLiteral("recorded build: cannot read %1: %2").arg(path, file.errorString()));
    QByteArray data = file.read(maxFileSize + 1);
    if (data.size() > maxFileSize)
        return makeError(ErrorKind::TooLarge, QStringLiteral("recorded build: %1 is larger than %2 bytes").arg(path).arg(maxFileSize));
    return data;
}

Result<QByteArray> RecordedSource::patchTable(QStringView name)
{
    if (name != u"versions" && name != u"cdns")
        return makeError(ErrorKind::NotFound, QStringLiteral("recorded build: there is no patch-service table '%1'").arg(name));
    return readFile(name.toString());
}

Result<QByteArray> RecordedSource::object(TactObject kind, const Md5 &key)
{
    QLatin1StringView suffix;
    switch (kind) {
    case TactObject::BuildConfig: suffix = QLatin1StringView(".buildconfig"); break;
    case TactObject::CdnConfig: suffix = QLatin1StringView(".cdnconfig"); break;
    case TactObject::EncodingTable: suffix = QLatin1StringView(".encoding"); break;
    case TactObject::InstallManifest: suffix = QLatin1StringView(".install"); break;
    case TactObject::ArchiveIndex: suffix = QLatin1StringView(".index"); break;
    case TactObject::LooseObject: suffix = QLatin1StringView(".loose"); break;
    }
    return readFile(toHex(key) + suffix);
}

Result<QByteArray> RecordedSource::archiveRange(const Md5 &archive, quint64 offset, quint64 size)
{
    if (size == 0 || offset > std::numeric_limits<quint64>::max() - (size - 1))
        return makeError(ErrorKind::Malformed, QStringLiteral("recorded build: the range %1+%2 is not a range").arg(offset).arg(size));
    auto data = readFile(QStringLiteral("%1.%2-%3.range").arg(toHex(archive)).arg(offset).arg(offset + size - 1));
    if (data && quint64(data->size()) != size)
        return makeError(ErrorKind::Mismatch,
                         QStringLiteral("recorded build: the range %1+%2 holds %3 bytes").arg(offset).arg(size).arg(data->size()));
    return data;
}

} // namespace tavern
