// SPDX-License-Identifier: GPL-3.0-or-later
#include "archiveindex.h"

#include <algorithm>
#include <limits>

#include "bytereader.h"

namespace tavern {

namespace {

constexpr quint8 supportedVersion = 1;
constexpr quint8 keySize = 16;
constexpr quint8 hashSize = 8;

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("archive index: ") + message);
}

Error mismatch(const QString &message)
{
    return makeError(ErrorKind::Mismatch, QStringLiteral("archive index: ") + message);
}

Error unsupported(const QString &message)
{
    return makeError(ErrorKind::Unsupported, QStringLiteral("archive index: ") + message);
}

bool allZero(QByteArrayView bytes)
{
    return std::all_of(bytes.begin(), bytes.end(), [](char byte) { return byte == 0; });
}

bool isZeroKey(const Md5 &key)
{
    return std::all_of(key.begin(), key.end(), [](quint8 byte) { return byte == 0; });
}

// The first 8 bytes of the MD5 of `data`, the truncated hash the index uses
// for its blocks, its TOC and its footer.
std::array<quint8, hashSize> shortHash(QByteArrayView data)
{
    const Md5 full = md5Of(data);
    std::array<quint8, hashSize> hash{};
    std::copy_n(full.begin(), hashSize, hash.begin());
    return hash;
}

QString hexOf(const std::array<quint8, hashSize> &hash)
{
    Md5 padded{};
    std::copy(hash.begin(), hash.end(), padded.begin());
    return toHex(padded).left(2 * hashSize);
}

} // namespace

std::optional<ArchiveIndexEntry> ArchiveIndex::find(const Md5 &encodingKey) const
{
    const auto found = std::lower_bound(m_entries.cbegin(), m_entries.cend(), encodingKey,
                                        [](const ArchiveIndexEntry &entry, const Md5 &key) { return entry.encodingKey < key; });
    if (found == m_entries.cend() || found->encodingKey != encodingKey)
        return std::nullopt;
    return *found;
}

std::optional<quint32> archiveIndexEntryCount(QByteArrayView data)
{
    if (data.size() < archiveIndexFooterSize)
        return std::nullopt;
    // tocHash 8, version 1, reserved 2, five one-byte fields, then the count.
    ByteReader reader(data.last(archiveIndexFooterSize).sliced(16, 4));
    const auto count = reader.u32le();
    return count ? std::optional<quint32>(*count) : std::nullopt;
}

Result<ArchiveIndex> parseArchiveIndex(QByteArrayView data, const Md5 &archive)
{
    if (data.size() < archiveIndexFooterSize)
        return malformed(QStringLiteral("the index is %1 bytes, shorter than its footer").arg(data.size()));
    const QByteArrayView footerBytes = data.last(archiveIndexFooterSize);

    // 1. The name: the MD5 of the footer as stored, checksums included.
    const Md5 name = md5Of(footerBytes);
    if (name != archive)
        return mismatch(QStringLiteral("the footer's MD5 %1 is not the archive's name %2").arg(toHex(name), toHex(archive)));

    ArchiveIndex index;
    ArchiveIndexFooter &footer = index.m_footer;
    ByteReader reader(footerBytes);
    const auto tocHash = reader.array<hashSize>();
    const auto version = reader.u8();
    const auto reserved = reader.bytes(2);
    const auto blockSizeKiB = reader.u8();
    const auto offsetBytes = reader.u8();
    const auto sizeBytes = reader.u8();
    const auto keyBytes = reader.u8();
    const auto hashBytes = reader.u8();
    const auto entryCount = reader.u32le();
    const auto footerHash = reader.array<hashSize>();
    if (!tocHash || !version || !reserved || !blockSizeKiB || !offsetBytes || !sizeBytes || !keyBytes || !hashBytes
        || !entryCount || !footerHash)
        return malformed(QStringLiteral("the footer cannot be read"));
    footer = ArchiveIndexFooter{*tocHash, *version, *blockSizeKiB, *offsetBytes, *sizeBytes, *keyBytes, *hashBytes,
                                *entryCount, *footerHash};

    // 2. The footer's own checksum, computed with zeros in its place.
    QByteArray checked = footerBytes.sliced(hashSize, 12).toByteArray();
    checked.append(QByteArray(hashSize, '\0'));
    if (shortHash(checked) != footer.footerHash)
        return mismatch(QStringLiteral("the footer's checksum %1 does not match its fields (%2)")
                            .arg(hexOf(footer.footerHash), hexOf(shortHash(checked))));

    // 3. The profile.
    if (footer.version != supportedVersion)
        return unsupported(QStringLiteral("version %1 is not supported (only 1)").arg(footer.version));
    if (!allZero(*reserved))
        return unsupported(QStringLiteral("the reserved footer bytes are not zero"));
    if (footer.keyBytes != keySize || footer.hashBytes != hashSize)
        return unsupported(QStringLiteral("%1-byte keys and %2-byte hashes are not supported (only 16 and 8)")
                               .arg(footer.keyBytes)
                               .arg(footer.hashBytes));
    if (footer.offsetBytes == 0)
        return unsupported(QStringLiteral("an index without offsets (a loose-object index) is not supported"));
    if (footer.offsetBytes > 8 || footer.sizeBytes == 0 || footer.sizeBytes > 8)
        return unsupported(QStringLiteral("%1-byte offsets and %2-byte sizes are not supported")
                               .arg(footer.offsetBytes)
                               .arg(footer.sizeBytes));
    if (footer.blockSizeKiB == 0)
        return malformed(QStringLiteral("the block size is zero"));

    // 4. Whole blocks, then the TOC (one last key and one hash per block).
    const qsizetype blockSize = qsizetype(footer.blockSizeKiB) * 1024;
    const qsizetype perBlock = blockSize + keySize + hashSize;
    const qsizetype body = data.size() - archiveIndexFooterSize;
    if (body % perBlock != 0 || body == 0)
        return malformed(QStringLiteral("%1 bytes before the footer are not whole %2-byte blocks with their TOC entries")
                             .arg(body)
                             .arg(blockSize));
    const qsizetype blockCount = body / perBlock;
    const QByteArrayView toc = data.sliced(blockCount * blockSize, blockCount * (keySize + hashSize));

    // 5. The checksums of the TOC and of every block.
    if (shortHash(toc) != footer.tocHash)
        return mismatch(QStringLiteral("the TOC's checksum %1 is not the footer's %2").arg(hexOf(shortHash(toc)), hexOf(footer.tocHash)));
    ByteReader tocReader(toc);
    QList<Md5> lastKeys;
    lastKeys.reserve(blockCount);
    for (qsizetype i = 0; i < blockCount; ++i) {
        const auto key = tocReader.array<keySize>();
        if (!key)
            return malformed(QStringLiteral("the TOC cannot be read"));
        lastKeys.append(*key);
    }
    for (qsizetype i = 0; i < blockCount; ++i) {
        const auto hash = tocReader.array<hashSize>();
        if (!hash)
            return malformed(QStringLiteral("the TOC cannot be read"));
        if (shortHash(data.sliced(i * blockSize, blockSize)) != *hash)
            return mismatch(QStringLiteral("block %1 does not match its checksum %2").arg(i).arg(hexOf(*hash)));
    }

    // 6. The entries.
    const qsizetype recordSize = keySize + footer.sizeBytes + footer.offsetBytes;
    index.m_entries.reserve(qsizetype(std::min<quint64>(footer.entryCount, quint64(blockCount * (blockSize / recordSize)))));
    index.m_blockEntryCounts.reserve(blockCount);
    std::optional<Md5> previous;
    for (qsizetype block = 0; block < blockCount; ++block) {
        const QByteArrayView blockBytes = data.sliced(block * blockSize, blockSize);
        ByteReader entries(blockBytes);
        qsizetype used = 0;
        // Where the zero padding after the block's last entry starts: at a
        // zero key, or where no whole entry fits any more.
        qsizetype paddingStart = -1;
        while (paddingStart < 0) {
            if (entries.remaining() < recordSize) {
                paddingStart = entries.offset();
                break;
            }
            const qsizetype recordStart = entries.offset();
            const auto key = entries.array<keySize>();
            const auto size = entries.uintBe(footer.sizeBytes);
            const auto offset = entries.uintBe(footer.offsetBytes);
            if (!key || !size || !offset)
                return malformed(QStringLiteral("block %1 cannot be read").arg(block));
            if (isZeroKey(*key)) {
                paddingStart = recordStart;
                break;
            }
            if (previous && !(*previous < *key))
                return malformed(QStringLiteral("block %1: key %2 does not follow %3 in order")
                                     .arg(block)
                                     .arg(toHex(*key), toHex(*previous)));
            if (*size == 0)
                return malformed(QStringLiteral("block %1: the object %2 has size zero").arg(block).arg(toHex(*key)));
            if (*offset > std::numeric_limits<quint64>::max() - *size)
                return malformed(QStringLiteral("block %1: the object %2 ends past 2^64").arg(block).arg(toHex(*key)));
            index.m_entries.append(ArchiveIndexEntry{*key, *size, *offset});
            previous = *key;
            ++used;
        }
        if (!allZero(blockBytes.sliced(paddingStart)))
            return malformed(QStringLiteral("block %1 has non-zero bytes after its last entry").arg(block));
        if (used == 0)
            return malformed(QStringLiteral("block %1 holds no entry").arg(block));
        if (*previous != lastKeys.at(block))
            return mismatch(QStringLiteral("block %1 ends with %2, the TOC says %3")
                                .arg(block)
                                .arg(toHex(*previous), toHex(lastKeys.at(block))));
        index.m_blockEntryCounts.append(used);
    }
    if (quint64(index.m_entries.size()) != footer.entryCount)
        return mismatch(QStringLiteral("the index holds %1 entries, its footer counts %2").arg(index.m_entries.size()).arg(footer.entryCount));
    return index;
}

} // namespace tavern
