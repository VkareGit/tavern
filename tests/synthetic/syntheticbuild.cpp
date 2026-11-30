// SPDX-License-Identifier: GPL-3.0-or-later
#include "syntheticbuild.h"

#include <QPair>

#include <algorithm>
#include <functional>
#include <map>

#include "blteencoder.h"
#include "cdnurl.h"

namespace tavern::test {

namespace {

void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int shift = 8 * (width - 1); shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

void appendKey(QByteArray &out, const Md5 &key)
{
    out.append(reinterpret_cast<const char *>(key.data()), qsizetype(key.size()));
}

QByteArray dataPath(const Md5 &key, QStringView suffix = {})
{
    return "/" + cdnPath(QString::fromLatin1(syntheticCdnPath), CdnArea::Data, key, suffix)->toLatin1();
}

QByteArray configPath(const Md5 &key)
{
    return "/" + cdnPath(QString::fromLatin1(syntheticCdnPath), CdnArea::Config, key)->toLatin1();
}

QByteArray hex(const Md5 &key)
{
    return toHex(key).toLatin1();
}

QByteArray hexOf(QByteArrayView bytes)
{
    return bytes.toByteArray().toHex();
}

// A key for a file the build names but does not serve (a download
// manifest, a patch archive): the MD5 of a sentence saying so.
Md5 madeUpKey(const QByteArray &what, const QString &versionsName)
{
    return md5Of("synthetic " + what + " of " + versionsName.toLatin1());
}

QList<SyntheticTag> defaultTags()
{
    // The order of the first synthetic builds: by name.
    return {{"EU", 2}, {"OSX", 1}, {"Production", 8}, {"Windows", 1}, {"deDE", 3}, {"enUS", 3}};
}

// One record of each half of the encoding table.
struct EncodingRecord {
    Md5 contentKey{};
    quint64 contentSize = 0;
    Md5 encodingKey{};
    quint64 encodedSize = 0;
    QByteArray espec;
};

// Pages of `pageSize` bytes from records, each page padded with zeros; the
// first key of every page in `first`.
template <typename Record>
QList<QByteArray> pagesOf(const QList<Record> &records, qsizetype pageSize, QList<Md5> &first,
                          const std::function<QByteArray(const Record &)> &bytesOf, const std::function<Md5(const Record &)> &keyOf,
                          const QByteArray &end = {})
{
    QList<QByteArray> pages;
    QByteArray page;
    for (const Record &record : records) {
        const QByteArray bytes = bytesOf(record);
        if (page.size() + bytes.size() > pageSize) {
            pages.append(page + QByteArray(pageSize - page.size(), '\0'));
            page.clear();
        }
        if (page.isEmpty())
            first.append(keyOf(record));
        page += bytes;
    }
    if (!end.isEmpty()) {
        if (page.size() + end.size() > pageSize) {
            pages.append(page + QByteArray(pageSize - page.size(), '\0'));
            page.clear();
        }
        page += end;
    }
    pages.append(page + QByteArray(pageSize - page.size(), '\0'));
    return pages;
}

// The encoding table (EN, https://wowdev.wiki/TACT#Encoding_table): one
// encoding key per content key, 4 KiB pages, the end record after the last
// encoded record, the ESpec dictionary sorted, and the table's own ESpec
// after the pages. Returns the table and the ESpec its BLTE object uses:
// one chunk per section, the ESpec dictionary and the trailing ESpec
// compressed, as in the recorded build's ("b:{22=n,106=z,...,*=z}").
QPair<QByteArray, QByteArray> encodingTable(QList<EncodingRecord> records, SyntheticFacts &facts)
{
    constexpr qsizetype pageSize = 4096;
    QList<QByteArray> especs;
    for (const EncodingRecord &record : std::as_const(records))
        if (!especs.contains(record.espec))
            especs.append(record.espec);
    std::sort(especs.begin(), especs.end());
    QByteArray especBlock;
    for (const QByteArray &espec : std::as_const(especs))
        especBlock += espec + '\0';

    std::sort(records.begin(), records.end(), [](const EncodingRecord &a, const EncodingRecord &b) { return a.contentKey < b.contentKey; });
    QList<Md5> contentFirst, encodedFirst;
    const QList<QByteArray> contentPages = pagesOf<EncodingRecord>(
        records, pageSize, contentFirst,
        [](const EncodingRecord &record) {
            QByteArray bytes;
            bytes.append('\x01');
            appendBe(bytes, record.contentSize, 5);
            appendKey(bytes, record.contentKey);
            appendKey(bytes, record.encodingKey);
            return bytes;
        },
        [](const EncodingRecord &record) { return record.contentKey; });
    facts.contentKeyMin = records.first().contentKey;
    facts.contentKeyMax = records.last().contentKey;
    std::sort(records.begin(), records.end(), [](const EncodingRecord &a, const EncodingRecord &b) { return a.encodingKey < b.encodingKey; });
    // The end record: 16 zero bytes, ff ff ff ff, 5 zero bytes.
    const QByteArray endRecord = QByteArray(16, '\0') + QByteArray(4, '\xff') + QByteArray(5, '\0');
    const QList<QByteArray> encodedPages = pagesOf<EncodingRecord>(
        records, pageSize, encodedFirst,
        [&especs](const EncodingRecord &record) {
            QByteArray bytes;
            appendKey(bytes, record.encodingKey);
            appendBe(bytes, quint64(especs.indexOf(record.espec)), 4);
            appendBe(bytes, record.encodedSize, 5);
            return bytes;
        },
        [](const EncodingRecord &record) { return record.encodingKey; }, endRecord);
    facts.encodedKeyMin = records.first().encodingKey;
    facts.encodedKeyMax = records.last().encodingKey;

    QByteArray out("EN");
    out.append('\x01');
    out.append('\x10');
    out.append('\x10');
    appendBe(out, pageSize / 1024, 2);
    appendBe(out, pageSize / 1024, 2);
    appendBe(out, quint64(contentPages.size()), 4);
    appendBe(out, quint64(encodedPages.size()), 4);
    out.append('\0');
    appendBe(out, quint64(especBlock.size()), 4);
    out += especBlock;
    for (qsizetype i = 0; i < contentPages.size(); ++i) {
        appendKey(out, contentFirst.at(i));
        appendKey(out, md5Of(contentPages.at(i)));
    }
    for (const QByteArray &p : contentPages)
        out += p;
    for (qsizetype i = 0; i < encodedPages.size(); ++i) {
        appendKey(out, encodedFirst.at(i));
        appendKey(out, md5Of(encodedPages.at(i)));
    }
    for (const QByteArray &p : encodedPages)
        out += p;
    const QByteArray tableEspec = "b:{22=n," + QByteArray::number(especBlock.size()) + "=z," + QByteArray::number(32 * contentPages.size())
                                  + "=n," + QByteArray::number(pageSize * contentPages.size()) + "=n,"
                                  + QByteArray::number(32 * encodedPages.size()) + "=n,"
                                  + QByteArray::number(pageSize * encodedPages.size()) + "=n,*=z}";
    out += tableEspec;

    facts.contentPages = quint32(contentPages.size());
    facts.encodedPages = quint32(encodedPages.size());
    facts.especBlockBytes = especBlock.size();
    facts.especs = especs;
    facts.tableEspec = tableEspec;
    facts.contentKeys = records.size();
    facts.encodedKeys = records.size();
    return {out, tableEspec};
}

// The install manifest (IN, https://wowdev.wiki/TACT#Install_manifest):
// the tags with one bit per entry, then the entries. Its BLTE object has
// two chunks, the header and tags compressed and the entries stored, as
// the recorded build's ("b:{485996=z,3688047=n}").
QPair<QByteArray, QByteArray> installManifest(const QList<SyntheticFile> &files, const QList<SyntheticTag> &tags, SyntheticFacts &facts)
{
    QByteArray out("IN");
    out.append('\x01');
    out.append('\x10');
    appendBe(out, quint64(tags.size()), 2);
    appendBe(out, quint64(files.size()), 4);
    const qsizetype maskSize = (files.size() + 7) / 8;
    for (const SyntheticTag &tag : tags) {
        out += tag.name;
        out.append('\0');
        appendBe(out, tag.type, 2);
        QByteArray mask(maskSize, '\0');
        for (qsizetype i = 0; i < files.size(); ++i)
            if (files.at(i).tags.contains(tag.name))
                mask[i / 8] = static_cast<char>(mask.at(i / 8) | (0x80 >> (i % 8)));
        out += mask;
    }
    const qsizetype head = out.size();
    for (const SyntheticFile &file : files) {
        out += file.path;
        out.append('\0');
        appendKey(out, md5Of(file.content));
        appendBe(out, quint64(file.content.size()), 4);
    }
    facts.entriesStart = head;
    return {out, "b:{" + QByteArray::number(head) + "=z," + QByteArray::number(out.size() - head) + "=n}"};
}

// A block index (https://wowdev.wiki/TACT#Archive_Indexes_(.index)): 4 KiB
// blocks of entries sorted by key, the TOC (last key of every block, then
// the first 8 bytes of every block's MD5) and the 28-byte footer; the name
// is the MD5 of the footer. Archive indexes have 4-byte offsets, the
// loose-object index none.
QByteArray blockIndex(QList<SyntheticObject> members, int offsetBytes, Md5 &name, SyntheticIndexFacts *facts)
{
    std::sort(members.begin(), members.end(), [](const SyntheticObject &a, const SyntheticObject &b) { return a.encodingKey < b.encodingKey; });
    constexpr qsizetype blockSize = 4096;
    const qsizetype entrySize = 16 + 4 + offsetBytes;
    const qsizetype perBlock = blockSize / entrySize;
    QList<QByteArray> blocks;
    QList<Md5> lastKeys;
    for (qsizetype i = 0; i < members.size(); i += perBlock) {
        QByteArray block;
        for (qsizetype n = i; n < std::min(members.size(), i + perBlock); ++n) {
            appendKey(block, members.at(n).encodingKey);
            appendBe(block, members.at(n).encodedSize, 4);
            if (offsetBytes > 0)
                appendBe(block, members.at(n).offset, offsetBytes);
        }
        lastKeys.append(members.at(std::min(members.size(), i + perBlock) - 1).encodingKey);
        blocks.append(block + QByteArray(blockSize - block.size(), '\0'));
    }
    QByteArray toc;
    for (const Md5 &key : std::as_const(lastKeys))
        appendKey(toc, key);
    for (const QByteArray &block : std::as_const(blocks))
        toc += QByteArray(reinterpret_cast<const char *>(md5Of(block).data()), 8);
    QByteArray footer(reinterpret_cast<const char *>(md5Of(toc).data()), 8);
    // Version 1, two reserved zeros, 4 KiB blocks, the offset width, 4-byte
    // sizes, 16-byte keys, 8-byte hashes, then the count (little-endian).
    footer.append('\x01');
    footer.append('\0');
    footer.append('\0');
    footer.append('\x04');
    footer.append(char(offsetBytes));
    footer.append('\x04');
    footer.append('\x10');
    footer.append('\x08');
    const quint32 count = quint32(members.size());
    for (int i = 0; i < 4; ++i)
        footer.append(static_cast<char>((count >> (8 * i)) & 0xff));
    const QByteArray checked = footer.sliced(8) + QByteArray(8, '\0');
    footer += QByteArray(reinterpret_cast<const char *>(md5Of(checked).data()), 8);
    QByteArray out;
    for (const QByteArray &block : std::as_const(blocks))
        out += block;
    out += toc + footer;
    name = md5Of(footer);
    if (facts) {
        facts->bytes = out.size();
        facts->blocks = blocks.size();
        facts->entries = members.size();
        facts->tocChecksum = hexOf(QByteArrayView(footer).first(8));
        facts->footerChecksum = hexOf(QByteArrayView(footer).sliced(20, 8));
        facts->firstKey = members.first().encodingKey;
        facts->firstSize = members.first().encodedSize;
        facts->firstOffset = members.first().offset;
        facts->lastKey = members.last().encodingKey;
        facts->lastSize = members.last().encodedSize;
        facts->lastOffset = members.last().offset;
        for (const SyntheticObject &member : std::as_const(members))
            facts->keys.append(member.encodingKey);
    }
    return out;
}

// The default chunks of blteOf: `chunkSize` bytes each, stored and zlib in
// turn; one empty stored chunk for no content.
QList<QPair<qint64, char>> alternatingChunks(qsizetype size, qsizetype chunkSize)
{
    QList<QPair<qint64, char>> chunks;
    for (qsizetype at = 0, n = 0; at < size || n == 0; at += chunkSize, ++n) {
        chunks.append({std::min<qint64>(chunkSize, size - at), n % 2 == 1 ? 'Z' : 'N'});
        if (at + chunkSize >= size)
            break;
    }
    return chunks;
}

// An ESpec that names every chunk with its size, so it lays out exactly these.
QByteArray exactEspec(const QList<QPair<qint64, char>> &chunks)
{
    QList<QByteArray> blocks;
    for (const auto &[size, mode] : chunks)
        blocks.append((size > 0 ? QByteArray::number(size) : QByteArray("*")) + (mode == 'Z' ? "=z" : "=n"));
    return "b:{" + blocks.join(',') + "}";
}

// The BLTE object of a file, by its ESpec or the default chunks.
void encode(SyntheticObject &object, const SyntheticFile &file)
{
    const QList<QPair<qint64, char>> chunks = alternatingChunks(file.content.size(), 4096);
    const BlteEncoded encoded = encodeBlte(file.content, file.espec.isEmpty() ? exactEspec(chunks) : file.espec);
    object.encoded = encoded.object;
    object.encodingKey = encoded.encodingKey;
    object.modes = encoded.modes;
    object.espec = file.espec.isEmpty() ? especOfChunks(chunks) : file.espec;
}

// Bytes between two archive members, as between unrelated objects of a
// real archive.
QByteArray filler(const SyntheticLayout &layout, qsizetype member)
{
    return QByteArray(layout.varyFiller ? 1 + (member * 37) % 61 : 7, '\xee');
}

QByteArray versionsTable(const SyntheticBuild &build, const SyntheticLayout &layout, quint64 seqn, qsizetype &rows)
{
    const QByteArray productConfig = layout.fullConfigs ? hex(madeUpKey("product config", build.versionsName)) : QByteArray();
    QByteArray table = "Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|KeyRing!HEX:16|BuildId!DEC:4|"
                       "VersionsName!String:0|ProductConfig!HEX:16\n## seqn = "
                       + QByteArray::number(seqn) + "\n";
    rows = 0;
    for (const QByteArray &region : layout.versionsRegions) {
        table += region + "|" + hex(build.buildConfig) + "|" + hex(build.cdnConfig) + "||" + QByteArray::number(build.buildId) + "|"
                 + build.versionsName.toLatin1() + "|" + productConfig + "\n";
        ++rows;
    }
    if (!layout.otherBuildRegion.isEmpty()) {
        // A row of another build (as a real table has for a store that
        // gets a build of its own), whose configs this build does not serve.
        table += layout.otherBuildRegion + "|" + hex(madeUpKey("build config of another build", build.versionsName)) + "|"
                 + hex(build.cdnConfig) + "||" + QByteArray::number(build.buildId + 1) + "|" + build.versionsName.toLatin1() + ".other|"
                 + productConfig + "\n";
        ++rows;
    }
    return table;
}

QByteArray cdnsTable(const SyntheticLayout &layout, quint64 seqn, qsizetype &rows, QMap<QByteArray, QList<QByteArray>> &hostsByName)
{
    QByteArray table = "Name!STRING:0|Path!STRING:0|Hosts!STRING:0|Servers!STRING:0|ConfigPath!STRING:0\n## seqn = " + QByteArray::number(seqn)
                       + "\n";
    rows = 0;
    for (qsizetype i = 0; i < layout.cdnsRegions.size(); ++i) {
        QList<QByteArray> hosts = layout.cdnHosts;
        // The third row names one host more, when there are several.
        if (hosts.size() >= 2 && i == 2)
            hosts.append(layout.cdnsRegions.at(i) + ".cdn.invalid");
        QList<QByteArray> servers;
        for (const QByteArray &host : std::as_const(hosts))
            servers.append("http://" + host + "/?maxhosts=4");
        if (layout.fullConfigs)
            for (const QByteArray &host : std::as_const(hosts))
                servers.append("https://" + host + "/?maxhosts=4&fallback=1");
        hostsByName.insert(layout.cdnsRegions.at(i), hosts);
        table += layout.cdnsRegions.at(i) + "|" + syntheticCdnPath + "|" + hosts.join(' ') + "|" + servers.join(' ') + "|tpr/configs/data\n";
        ++rows;
    }
    return table;
}

qsizetype fieldCount(const QByteArray &config)
{
    qsizetype count = 0;
    for (const QByteArray &line : config.split('\n'))
        if (line.contains(" = "))
            ++count;
    return count;
}

} // namespace

QByteArray looseObjectIndex(QList<SyntheticObject> objects, Md5 &name, SyntheticIndexFacts *facts)
{
    // The same blocks, TOC and footer as an archive index, with entries of a
    // key and a 4-byte size: 204 to a 4 KiB block, 16 bytes of padding, as
    // in Blizzard's loose-object index (measured).
    return blockIndex(std::move(objects), 0, name, facts);
}

QByteArray blteOf(const QByteArray &content, qsizetype chunkSize)
{
    return encodeBlte(content, exactEspec(alternatingChunks(content.size(), chunkSize))).object;
}

Md5 blteKey(const QByteArray &encoded)
{
    const quint32 headerSize = (quint32(quint8(encoded.at(4))) << 24) | (quint32(quint8(encoded.at(5))) << 16)
                               | (quint32(quint8(encoded.at(6))) << 8) | quint32(quint8(encoded.at(7)));
    return md5Of(QByteArrayView(encoded).first(qsizetype(headerSize)));
}

QList<SyntheticObject> SyntheticBuild::newObjects(const SyntheticBuild &earlier) const
{
    QList<SyntheticObject> list;
    for (auto it = objects.cbegin(); it != objects.cend(); ++it)
        if (!earlier.objects.contains(it.key()))
            list.append(*it);
    return list;
}

SyntheticBuild makeBuild(const QList<SyntheticFile> &files, const QString &versionsName, quint32 buildId, const SyntheticBuild *earlier,
                         bool withFileIndex)
{
    SyntheticLayout layout;
    layout.withFileIndex = withFileIndex;
    return makeBuild(files, versionsName, buildId, layout, earlier);
}

SyntheticBuild makeBuild(const QList<SyntheticFile> &files, const QString &versionsName, quint32 buildId, const SyntheticLayout &layout,
                         const SyntheticBuild *earlier)
{
    SyntheticBuild build;
    build.versionsName = versionsName;
    build.buildId = buildId;
    build.files = files;
    build.tags = layout.tags.isEmpty() ? defaultTags() : layout.tags;
    SyntheticFacts &facts = build.facts;

    // Every distinct content, with an earlier build's place where it had one.
    std::map<Md5, SyntheticObject> byContent;
    QList<Md5> newMembers;
    for (const SyntheticFile &file : files) {
        const Md5 key = md5Of(file.content);
        if (byContent.count(key))
            continue;
        if (earlier && earlier->objects.contains(toHex(key))) {
            byContent.emplace(key, earlier->objects.value(toHex(key)));
            continue;
        }
        SyntheticObject object;
        object.contentKey = key;
        encode(object, file);
        object.contentSize = quint64(file.content.size());
        object.encodedSize = quint64(object.encoded.size());
        object.loose = file.loose;
        if (file.loose)
            object.path = dataPath(object.encodingKey);
        else
            newMembers.append(key);
        byContent.emplace(key, object);
    }

    // An earlier build's loose-object index is not an archive's.
    const QByteArray earlierFileIndex = earlier && earlier->fileIndex ? dataPath(*earlier->fileIndex, u".index") : QByteArray();
    if (earlier) {
        for (auto it = earlier->whole.cbegin(); it != earlier->whole.cend(); ++it)
            if (it.key().endsWith(".index") && it.key() != earlierFileIndex)
                build.whole.insert(it.key(), it.value());
        build.archives = earlier->archives;
        for (auto it = earlier->facts.indexes.cbegin(); it != earlier->facts.indexes.cend(); ++it)
            if (!earlier->fileIndex || it.key() != hex(*earlier->fileIndex))
                facts.indexes.insert(it.key(), it.value());
    }
    // An archive of an earlier build that no file of this one uses.
    if (!earlier && layout.unusedArchiveMembers > 0) {
        QList<SyntheticObject> members;
        QByteArray body;
        for (int i = 0; i < layout.unusedArchiveMembers; ++i) {
            SyntheticFile old{"old/" + QByteArray::number(i), "content of an earlier build " + QByteArray::number(i) + " "
                                                                   + versionsName.toLatin1().repeated(1 + i % 5)};
            old.espec = i % 2 ? "b:{*=z}" : "b:{*=n}";
            SyntheticObject object;
            object.contentKey = md5Of(old.content);
            encode(object, old);
            object.contentSize = quint64(old.content.size());
            object.encodedSize = quint64(object.encoded.size());
            object.offset = quint64(body.size());
            body += object.encoded + filler(layout, i);
            members.append(object);
        }
        Md5 name{};
        SyntheticIndexFacts indexFacts;
        const QByteArray index = blockIndex(members, 4, name, &indexFacts);
        build.whole.insert(dataPath(name, u".index"), index);
        build.archives.insert(dataPath(name), body);
        facts.indexes.insert(hex(name), indexFacts);
    }
    // The new members, in the order of the files, `archiveMembers` to an archive.
    const qsizetype perArchive = layout.archiveMembers > 0 ? layout.archiveMembers : std::max<qsizetype>(1, newMembers.size());
    for (qsizetype from = 0; from < newMembers.size(); from += perArchive) {
        QList<SyntheticObject> members;
        QByteArray body;
        for (qsizetype i = from; i < std::min(newMembers.size(), from + perArchive); ++i) {
            SyntheticObject &object = byContent.at(newMembers.at(i));
            object.offset = quint64(body.size());
            body += object.encoded + filler(layout, i);
            members.append(object);
        }
        Md5 name{};
        SyntheticIndexFacts indexFacts;
        const QByteArray index = blockIndex(members, 4, name, &indexFacts);
        build.whole.insert(dataPath(name, u".index"), index);
        build.archives.insert(dataPath(name), body);
        facts.indexes.insert(hex(name), indexFacts);
        for (qsizetype i = from; i < std::min(newMembers.size(), from + perArchive); ++i)
            byContent.at(newMembers.at(i)).path = dataPath(name);
    }
    // The CDN config lists every archive, sorted by name.
    for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
        if (it.key().endsWith(".index")) {
            const QByteArray name = it.key().mid(it.key().lastIndexOf('/') + 1).chopped(6);
            build.archiveList.append(*md5FromHex(QString::fromLatin1(name)));
        }
    std::sort(build.archiveList.begin(), build.archiveList.end());

    QList<SyntheticObject> loose;
    QList<EncodingRecord> records;
    for (auto &[key, object] : byContent) {
        build.objects.insert(toHex(key), object);
        records.append(EncodingRecord{key, object.contentSize, object.encodingKey, object.encodedSize, object.espec});
        if (object.loose) {
            build.whole.insert(object.path, object.encoded);
            loose.append(object);
        }
    }
    // After the archive list is taken from the .index paths above.
    QByteArray fileIndexLines;
    if (layout.withFileIndex && !loose.isEmpty()) {
        Md5 name{};
        SyntheticIndexFacts indexFacts;
        const QByteArray index = looseObjectIndex(loose, name, &indexFacts);
        build.fileIndex = name;
        build.whole.insert(dataPath(name, u".index"), index);
        facts.indexes.insert(hex(name), indexFacts);
        fileIndexLines = "file-index = " + hex(name) + "\nfile-index-size = " + QByteArray::number(index.size()) + "\n";
    }

    // The install manifest, then the encoding table, which lists the
    // manifest's object too (as the recorded build's does).
    const auto [install, installEspec] = installManifest(files, build.tags, facts);
    const BlteEncoded installBlte = encodeBlte(install, installEspec);
    build.installContentKey = md5Of(install);
    build.installKey = installBlte.encodingKey;
    records.append(EncodingRecord{build.installContentKey, quint64(install.size()), build.installKey, quint64(installBlte.object.size()),
                                  installEspec});
    const auto [encoding, encodingEspec] = encodingTable(records, facts);
    const BlteEncoded encodingBlte = encodeBlte(encoding, encodingEspec);
    build.encodingContentKey = md5Of(encoding);
    build.encodingKey = encodingBlte.encodingKey;
    build.whole.insert(dataPath(build.encodingKey), encodingBlte.object);
    build.whole.insert(dataPath(build.installKey), installBlte.object);
    facts.encodingBytes = encoding.size();
    facts.encodingModes = encodingBlte.modes;
    facts.installBytes = install.size();
    facts.installModes = installBlte.modes;
    facts.installEspec = installEspec;

    const auto sizes = [](const QByteArray &decoded, const QByteArray &encoded) {
        return QByteArray::number(decoded.size()) + " " + QByteArray::number(encoded.size());
    };
    QByteArray buildConfig = "# Build Configuration\n\nroot = " + hex(md5Of("root " + versionsName.toLatin1())) + "\ninstall = "
                             + hex(build.installContentKey) + " " + hex(build.installKey) + "\ninstall-size = " + sizes(install, installBlte.object)
                             + "\n";
    if (layout.fullConfigs)
        buildConfig += "download = " + hex(madeUpKey("download manifest", versionsName)) + " "
                       + hex(madeUpKey("encoded download manifest", versionsName)) + "\ndownload-size = 4096 2048\nsize = "
                       + hex(madeUpKey("size manifest", versionsName)) + " " + hex(madeUpKey("encoded size manifest", versionsName))
                       + "\nsize-size = 1024 512\n";
    buildConfig += "encoding = " + hex(build.encodingContentKey) + " " + hex(build.encodingKey) + "\nencoding-size = "
                   + sizes(encoding, encodingBlte.object) + "\n";
    if (layout.fullConfigs)
        buildConfig += "patch-index = " + hex(madeUpKey("patch index", versionsName)) + " " + hex(madeUpKey("encoded patch index", versionsName))
                       + "\npatch-index-size = 2048 1024\npatch = " + hex(madeUpKey("patch manifest", versionsName))
                       + "\npatch-size = 4096\n";
    buildConfig += "build-name = " + versionsName.toLatin1() + "\nbuild-product = Hearthstone\nbuild-uid = hsb\n";
    if (layout.fullConfigs) {
        // A token in the form of a UUID, as the recorded build's.
        const QByteArray token = hex(madeUpKey("build token", versionsName));
        buildConfig += "build-token = " + token.left(8) + "-" + token.mid(8, 4) + "-" + token.mid(12, 4) + "-" + token.mid(16, 4) + "-"
                       + token.mid(20, 12) + "\nclient-version = 0.0.1\nfeature-placeholder = true\n";
    }
    facts.buildUid = {"hsb"};

    QByteArray archiveList, sizeList;
    for (const Md5 &archive : std::as_const(build.archiveList)) {
        archiveList += (archiveList.isEmpty() ? "" : " ") + hex(archive);
        sizeList += (sizeList.isEmpty() ? "" : " ") + QByteArray::number(build.whole.value(dataPath(archive, u".index")).size());
    }
    QByteArray cdnConfig = "# CDN Configuration\n\narchives = " + archiveList + "\narchives-index-size = " + sizeList + "\n";
    if (layout.fullConfigs) {
        facts.archiveGroup = {hex(madeUpKey("archive group", versionsName))};
        facts.patchArchives = {hex(madeUpKey("patch archive 1", versionsName)), hex(madeUpKey("patch archive 2", versionsName))};
        std::sort(facts.patchArchives.begin(), facts.patchArchives.end());
        cdnConfig += "archive-group = " + facts.archiveGroup.first() + "\npatch-archives = " + facts.patchArchives.join(' ')
                     + "\npatch-archives-index-size = 4124 8248\npatch-archive-group = " + hex(madeUpKey("patch archive group", versionsName))
                     + "\n";
    }
    cdnConfig += fileIndexLines;
    if (layout.fullConfigs)
        cdnConfig += "patch-file-index = " + hex(madeUpKey("patch file index", versionsName)) + "\npatch-file-index-size = 4124\n";
    build.buildConfig = md5Of(buildConfig);
    build.cdnConfig = md5Of(cdnConfig);
    build.whole.insert(configPath(build.buildConfig), buildConfig);
    build.whole.insert(configPath(build.cdnConfig), cdnConfig);
    facts.buildConfigFields = fieldCount(buildConfig);
    facts.cdnConfigFields = fieldCount(cdnConfig);

    facts.versionsSeqn = layout.versionsSeqn ? layout.versionsSeqn : buildId;
    facts.cdnsSeqn = layout.cdnsSeqn ? layout.cdnsSeqn : 1;
    facts.versionsTable = versionsTable(build, layout, facts.versionsSeqn, facts.versionsRows);
    facts.cdnsTable = cdnsTable(layout, facts.cdnsSeqn, facts.cdnsRows, facts.cdnHosts);
    facts.cdnConfigPath = "tpr/configs/data";
    build.cdnHost = facts.cdnHosts.value(layout.cdnsRegions.first()).first();
    build.whole.insert("/hsb/versions", facts.versionsTable);
    build.whole.insert("/hsb/cdns", facts.cdnsTable);
    return build;
}

} // namespace tavern::test
