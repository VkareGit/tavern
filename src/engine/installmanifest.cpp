// SPDX-License-Identifier: GPL-3.0-or-later
#include "installmanifest.h"

#include <QStringDecoder>

#include <algorithm>

#include "bytereader.h"

namespace tavern {

namespace {

constexpr quint8 supportedVersion = 1;
constexpr quint8 keySize = 16;
// The smallest entry: an empty path's terminator, the key and the size.
constexpr qsizetype smallestEntry = 1 + keySize + 4;

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("install manifest: ") + message);
}

// Strict UTF-8: a path with invalid bytes is refused rather than turned into
// replacement characters, which could make two different paths one. For the
// same reason a leading byte-order mark is kept as a character, not dropped
// (Qt's default).
std::optional<QString> decodeUtf8(QByteArrayView bytes)
{
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless | QStringDecoder::Flag::ConvertInitialBom);
    QString text = decoder.decode(bytes);
    if (decoder.hasError())
        return std::nullopt;
    return text;
}

} // namespace

bool InstallTag::covers(qsizetype index) const
{
    if (index < 0 || index / 8 >= mask.size())
        return false;
    return (static_cast<quint8>(mask.at(index / 8)) & (0x80u >> (index % 8))) != 0;
}

Result<const InstallTag *> InstallManifest::tag(QStringView name) const
{
    const InstallTag *found = nullptr;
    for (const InstallTag &tag : m_tags) {
        if (tag.name != name)
            continue;
        if (found)
            return makeError(ErrorKind::Ambiguous, QStringLiteral("install manifest: the tag '%1' is given more than once").arg(name));
        found = &tag;
    }
    if (!found)
        return makeError(ErrorKind::NotFound, QStringLiteral("install manifest: there is no tag '%1'").arg(name));
    return found;
}

Result<QList<qsizetype>> InstallManifest::select(const QStringList &names) const
{
    QList<const InstallTag *> wanted;
    for (const QString &name : names) {
        const auto found = tag(name);
        if (!found)
            return found.error();
        wanted.append(*found);
    }
    QList<qsizetype> selected;
    // Only the real entries are looked at: the last mask byte may have bits
    // set past the end of the list (two in the recorded manifest).
    for (qsizetype i = 0; i < m_entries.size(); ++i) {
        if (std::all_of(wanted.cbegin(), wanted.cend(), [i](const InstallTag *tag) { return tag->covers(i); }))
            selected.append(i);
    }
    return selected;
}

Result<InstallManifest> parseInstallManifest(QByteArrayView data)
{
    ByteReader reader(data);
    const auto magic = reader.bytes(2);
    const auto version = reader.u8();
    const auto contentKeySize = reader.u8();
    const auto tagCount = reader.u16be();
    const auto entryCount = reader.u32be();
    if (!magic || !version || !contentKeySize || !tagCount || !entryCount)
        return malformed(QStringLiteral("the manifest is shorter than its 10-byte header"));
    if (*magic != QByteArrayView("IN"))
        return malformed(QStringLiteral("the manifest does not start with 'IN'"));
    if (*version != supportedVersion)
        return makeError(ErrorKind::Unsupported, QStringLiteral("install manifest: version %1 is not supported (only 1)").arg(*version));
    if (*contentKeySize != keySize)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("install manifest: key length %1 is not supported (only 16)").arg(*contentKeySize));

    // At most 2^32 entries, so the mask length fits easily in 64 bits.
    const quint64 maskSize = (quint64(*entryCount) + 7) / 8;
    InstallManifest manifest;
    for (quint16 i = 0; i < *tagCount; ++i) {
        const auto name = reader.cString();
        const auto type = reader.u16be();
        const auto mask = reader.bytes(maskSize);
        if (!name || !type || !mask)
            return malformed(QStringLiteral("tag %1 of %2 runs past the end of the manifest").arg(i).arg(*tagCount));
        const auto text = decodeUtf8(*name);
        if (!text)
            return malformed(QStringLiteral("the name of tag %1 is not valid UTF-8").arg(i));
        manifest.m_tags.append(InstallTag{*text, *type, mask->toByteArray()});
    }

    // Reserve no more than the bytes left could hold, whatever the header
    // claims.
    manifest.m_entries.reserve(qsizetype(std::min<quint64>(*entryCount, quint64(reader.remaining() / smallestEntry))));
    for (quint32 i = 0; i < *entryCount; ++i) {
        const auto path = reader.cString();
        const auto key = reader.array<keySize>();
        const auto size = reader.u32be();
        if (!path || !key || !size)
            return malformed(QStringLiteral("entry %1 of %2 runs past the end of the manifest").arg(i).arg(*entryCount));
        const auto text = decodeUtf8(*path);
        if (!text)
            return malformed(QStringLiteral("the path of entry %1 is not valid UTF-8").arg(i));
        manifest.m_entries.append(InstallEntry{*text, *key, *size});
    }
    if (!reader.atEnd())
        return malformed(QStringLiteral("%1 bytes follow the last entry").arg(reader.remaining()));
    return manifest;
}

} // namespace tavern
