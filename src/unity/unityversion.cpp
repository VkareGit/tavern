// SPDX-License-Identifier: GPL-3.0-or-later
#include "unityversion.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include "bytereader.h"

namespace tavern::unity {

namespace {

// The first format with the 48-byte header (measured on the game's files).
constexpr quint32 firstLargeHeaderFormat = 22;
// No Unity release has a format anywhere near this; a larger number means
// the bytes are not a serialized file, or a layout this code has not seen.
constexpr quint32 largestKnownFormat = 64;
constexpr qsizetype versionOffset = 48;
constexpr qsizetype maxVersionBytes = 64;
// Enough for the header, the version and the platform.
constexpr qint64 headBytes = 128;

Error malformed(const QString &message) { return makeError(ErrorKind::Malformed, message); }

} // namespace

bool isUnityVersion(QStringView text)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{1,5}\\.[0-9]{1,3}\\.[0-9]{1,3}[a-z][0-9]{1,4}$"));
    return pattern.matchView(text).hasMatch();
}

Result<SerializedHeader> parseSerializedHeader(QByteArrayView head, qint64 fileSize)
{
    ByteReader reader(head);
    if (!reader.skip(8))
        return malformed(QStringLiteral("shorter than a serialized file header (%1 bytes)").arg(head.size()));
    const auto format = reader.u32be();
    if (!format)
        return malformed(QStringLiteral("shorter than a serialized file header (%1 bytes)").arg(head.size()));
    if (*format < firstLargeHeaderFormat)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("serialized file format %1 is older than 22; its version field is not "
                                        "verified on any Hearthstone file")
                             .arg(*format));
    if (*format > largestKnownFormat)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("serialized file format %1 is not a known Unity format").arg(*format));

    if (!reader.skip(4))
        return malformed(QStringLiteral("header ends before its endianness byte"));
    const auto endianness = reader.u8();
    const bool reserved = reader.skip(3);
    const auto metadataSize = reader.u32be();
    const auto declaredSize = reader.u64be();
    const auto dataOffset = reader.u64be();
    const bool reserved2 = reader.skip(8);
    if (!endianness || !reserved || !metadataSize || !declaredSize || !dataOffset || !reserved2)
        return malformed(QStringLiteral("header ends before the Unity version (%1 bytes)").arg(head.size()));
    if (*endianness != 0)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("big-endian metadata (endianness byte %1)").arg(*endianness));
    if (fileSize < 0 || *declaredSize != quint64(fileSize))
        return makeError(ErrorKind::Mismatch,
                         QStringLiteral("header says the file has %1 bytes, it has %2").arg(*declaredSize).arg(fileSize));
    if (*dataOffset > *declaredSize || *metadataSize > *declaredSize)
        return malformed(QStringLiteral("data offset %1 or metadata size %2 lies outside the file of %3 bytes")
                             .arg(*dataOffset)
                             .arg(*metadataSize)
                             .arg(*declaredSize));

    // The version must end within 64 bytes; a slice keeps cString from
    // searching the rest of the buffer for a zero.
    Q_ASSERT(reader.offset() == versionOffset);
    auto field = reader.slice(versionOffset, std::min(maxVersionBytes + 1, reader.remaining()));
    if (!field)
        return malformed(QStringLiteral("header ends before the Unity version"));
    const auto text = field->cString();
    if (!text)
        return malformed(QStringLiteral("the Unity version is not zero-terminated within %1 bytes").arg(maxVersionBytes));
    const QString version = QString::fromLatin1(*text);
    if (!isUnityVersion(version))
        return malformed(QStringLiteral("'%1' is not a Unity version").arg(QString::fromLatin1(text->toByteArray().toPercentEncoding())));
    if (!reader.skip(text->size() + 1))
        return malformed(QStringLiteral("header ends inside the Unity version"));
    const auto platform = reader.u32le();
    if (!platform)
        return malformed(QStringLiteral("header ends before the target platform"));
    if (*platform != platformStandaloneOsx)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("data built for platform %1, not for macOS (2)").arg(*platform));
    return SerializedHeader{*format, version, *platform};
}

namespace {

Result<SerializedHeader> readHeader(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(QFileInfo::exists(path) ? ErrorKind::Io : ErrorKind::NotFound,
                         QStringLiteral("%1: %2").arg(path, file.errorString()));
    const QByteArray head = file.read(headBytes);
    auto header = parseSerializedHeader(head, file.size());
    if (!header)
        return header.error().within(path);
    return header;
}

} // namespace

Result<QString> requiredUnityVersion(const QString &gameDir)
{
    const QString data = QDir(gameDir).filePath(QLatin1String(gameDataDir));
    const auto primary = readHeader(data + QLatin1String("/globalgamemanagers"));
    if (!primary)
        return primary.error();
    for (const char *witness : {"globalgamemanagers.assets", "resources.assets", "level0"}) {
        const QString path = data + QLatin1Char('/') + QLatin1String(witness);
        if (!QFile::exists(path))
            continue;
        const auto other = readHeader(path);
        if (!other)
            return other.error();
        if (other->unityVersion != primary->unityVersion)
            return makeError(ErrorKind::Mismatch, QStringLiteral("globalgamemanagers names Unity %1 but %2 names %3")
                                                      .arg(primary->unityVersion, QLatin1String(witness),
                                                           other->unityVersion));
    }
    return primary->unityVersion;
}

} // namespace tavern::unity
