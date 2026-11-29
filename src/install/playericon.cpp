// SPDX-License-Identifier: GPL-3.0-or-later
#include "playericon.h"

#include <QFile>

#include "filetree.h"

namespace tavern::install {

namespace {

quint32 bigEndian32(QByteArrayView bytes, qsizetype at)
{
    quint32 value = 0;
    for (qsizetype i = 0; i < 4; ++i)
        value = (value << 8) | quint8(bytes.at(at + i));
    return value;
}

} // namespace

Result<QByteArray> icnsElement(QByteArrayView icns, QByteArrayView type)
{
    if (icns.size() < 8 || icns.first(4) != QByteArrayView("icns"))
        return makeError(ErrorKind::Malformed, QStringLiteral("icns: no icns header"));
    const quint64 length = bigEndian32(icns, 4);
    if (length != quint64(icns.size()))
        return makeError(ErrorKind::Malformed, QStringLiteral("icns: the header says %1 bytes, the file has %2").arg(length).arg(icns.size()));
    qsizetype at = 8;
    while (at < icns.size()) {
        if (icns.size() - at < 8)
            return makeError(ErrorKind::Malformed, QStringLiteral("icns: a truncated element header at %1").arg(at));
        const quint64 size = bigEndian32(icns, at + 4);
        if (size < 8 || size > quint64(icns.size() - at))
            return makeError(ErrorKind::Malformed, QStringLiteral("icns: element at %1 has length %2").arg(at).arg(size));
        if (icns.sliced(at, 4) == type)
            return icns.sliced(at + 8, qsizetype(size) - 8).toByteArray();
        at += qsizetype(size);
    }
    return makeError(ErrorKind::NotFound, QStringLiteral("icns: no element %1").arg(QString::fromLatin1(type.toByteArray())));
}

Status writePlayerIcon(const QString &gameDir)
{
    const QString source = gameDir + u'/' + QLatin1String(playerIconSource);
    QFile file(source);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::NotFound, QStringLiteral("player icon: cannot read %1").arg(source));
    if (file.size() > (qint64(64) << 20))
        return makeError(ErrorKind::TooLarge, QStringLiteral("player icon: %1 is too large").arg(source));
    const QByteArray icns = file.readAll();
    auto png = icnsElement(icns, "ic08");
    if (!png)
        return png.error().within(source);
    const QString target = gameDir + u'/' + QLatin1String(playerIconTarget);
    const FileStat existing = statPath(target);
    if (existing.regular && existing.size == quint64(png->size()) && existing.mode == 0644) {
        const auto md5 = md5OfFile(target);
        if (md5 && *md5 == md5Of(*png))
            return {};
    }
    return writeFileAtomically(target, *png, 0644);
}

} // namespace tavern::install
