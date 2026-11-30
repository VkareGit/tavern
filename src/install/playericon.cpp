// SPDX-License-Identifier: GPL-3.0-or-later
#include "playericon.h"

#include <QFile>

#include "dirhandle.h"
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
    auto tree = fs::openDirectory(gameDir);
    if (!tree)
        return tree.error();
    return writePlayerIconAt(tree->get(), gameDir);
}

Status writePlayerIconAt(int tree, const QString &where)
{
    const QString source = where + u'/' + QLatin1String(playerIconSource);
    const fs::Fd fd(fs::openBeneath(tree, playerIconSource, O_RDONLY));
    QFile file;
    if (!fd.valid() || !file.open(fd.get(), QIODevice::ReadOnly, QFileDevice::DontCloseHandle))
        return makeError(ErrorKind::NotFound, QStringLiteral("player icon: cannot read %1").arg(source));
    if (file.size() > (qint64(64) << 20))
        return makeError(ErrorKind::TooLarge, QStringLiteral("player icon: %1 is too large").arg(source));
    const QByteArray icns = file.readAll();
    auto png = icnsElement(icns, "ic08");
    if (!png)
        return png.error().within(source);
    const QString target = where + u'/' + QLatin1String(playerIconTarget);
    const FileStat existing = statBeneath(tree, QLatin1String(playerIconTarget));
    if (existing.regular && existing.size == quint64(png->size()) && existing.mode == 0644) {
        const auto md5 = md5OfFileAt(tree, QLatin1String(playerIconTarget), target);
        if (md5 && *md5 == md5Of(*png))
            return {};
    }
    const auto [directory, name] = fs::splitLast(QLatin1String(playerIconTarget));
    auto parent = fs::makeDirectoriesBeneath(tree, directory, where + u'/' + directory);
    if (!parent)
        return parent.error();
    return fs::writeAtomicallyAt(parent->get(), name, *png, 0644, target);
}

} // namespace tavern::install
