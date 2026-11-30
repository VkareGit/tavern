// SPDX-License-Identifier: GPL-3.0-or-later
#include "syntheticbuild.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <map>

#include <zlib.h>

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

// The encoding table (EN, https://wowdev.wiki/TACT#Encoding_table): one encoding key per content key, 4 KiB
// pages, the end record after the last encoded record.
QByteArray encodingTable(const std::map<Md5, SyntheticObject> &byContent)
{
    constexpr qsizetype pageSize = 4096;
    const QByteArray especs("b:{*=n}\0b:{*=z}\0", 16);
    QList<QByteArray> contentPages, encodedPages;
    QList<Md5> contentFirst, encodedFirst;
    QByteArray page;
    for (const auto &[key, object] : byContent) {
        QByteArray record;
        record.append('\x01');
        appendBe(record, object.contentSize, 5);
        appendKey(record, key);
        appendKey(record, object.encodingKey);
        if (page.size() + record.size() > pageSize) {
            contentPages.append(page + QByteArray(pageSize - page.size(), '\0'));
            page.clear();
        }
        if (page.isEmpty())
            contentFirst.append(key);
        page += record;
    }
    contentPages.append(page + QByteArray(pageSize - page.size(), '\0'));
    std::map<Md5, const SyntheticObject *> byEncoding;
    for (const auto &[key, object] : byContent)
        byEncoding.emplace(object.encodingKey, &object);
    page.clear();
    for (const auto &[key, object] : byEncoding) {
        QByteArray record;
        appendKey(record, key);
        appendBe(record, 0, 4);
        appendBe(record, object->encodedSize, 5);
        if (page.size() + record.size() > pageSize) {
            encodedPages.append(page + QByteArray(pageSize - page.size(), '\0'));
            page.clear();
        }
        if (page.isEmpty())
            encodedFirst.append(key);
        page += record;
    }
    // The end record: 16 zero bytes, ff ff ff ff, 5 zero bytes.
    if (page.size() + 25 > pageSize) {
        encodedPages.append(page + QByteArray(pageSize - page.size(), '\0'));
        page.clear();
    }
    page += QByteArray(16, '\0') + QByteArray(4, '\xff') + QByteArray(5, '\0');
    encodedPages.append(page + QByteArray(pageSize - page.size(), '\0'));

    QByteArray out("EN");
    out.append('\x01');
    out.append('\x10');
    out.append('\x10');
    appendBe(out, 4, 2);
    appendBe(out, 4, 2);
    appendBe(out, quint64(contentPages.size()), 4);
    appendBe(out, quint64(encodedPages.size()), 4);
    out.append('\0');
    appendBe(out, quint64(especs.size()), 4);
    out += especs;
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
    return out + "b:{*=n}";
}

// The install manifest (IN, https://wowdev.wiki/TACT#Install_manifest).
QByteArray installManifest(const QList<SyntheticFile> &files)
{
    QList<QByteArray> tags;
    const QHash<QByteArray, quint16> types{{"OSX", 1}, {"Windows", 1}, {"EU", 2}, {"enUS", 3}, {"deDE", 3}, {"Production", 8}};
    for (auto it = types.cbegin(); it != types.cend(); ++it)
        tags.append(it.key());
    std::sort(tags.begin(), tags.end());
    QByteArray out("IN");
    out.append('\x01');
    out.append('\x10');
    appendBe(out, quint64(tags.size()), 2);
    appendBe(out, quint64(files.size()), 4);
    const qsizetype maskSize = (files.size() + 7) / 8;
    for (const QByteArray &tag : std::as_const(tags)) {
        out += tag;
        out.append('\0');
        appendBe(out, types.value(tag), 2);
        QByteArray mask(maskSize, '\0');
        for (qsizetype i = 0; i < files.size(); ++i)
            if (files.at(i).tags.contains(tag))
                mask[i / 8] = static_cast<char>(mask.at(i / 8) | (0x80 >> (i % 8)));
        out += mask;
    }
    for (const SyntheticFile &file : files) {
        out += file.path;
        out.append('\0');
        appendKey(out, md5Of(file.content));
        appendBe(out, quint64(file.content.size()), 4);
    }
    return out;
}

// An archive index (https://wowdev.wiki/TACT#Archive_Indexes_(.index)): 4 KiB blocks of 24-byte entries
// sorted by key, the TOC and the 28-byte footer; the archive's name is the
// MD5 of the footer.
QByteArray archiveIndex(QList<SyntheticObject> members, Md5 &name)
{
    std::sort(members.begin(), members.end(), [](const SyntheticObject &a, const SyntheticObject &b) { return a.encodingKey < b.encodingKey; });
    constexpr qsizetype blockSize = 4096;
    constexpr qsizetype perBlock = blockSize / 24;
    QList<QByteArray> blocks;
    QList<Md5> lastKeys;
    for (qsizetype i = 0; i < members.size(); i += perBlock) {
        QByteArray block;
        for (qsizetype n = i; n < std::min(members.size(), i + perBlock); ++n) {
            appendKey(block, members.at(n).encodingKey);
            appendBe(block, members.at(n).encodedSize, 4);
            appendBe(block, members.at(n).offset, 4);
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
    footer.append('\x01');
    footer.append('\0');
    footer.append('\0');
    footer.append('\x04');
    footer.append('\x04');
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
    return out;
}

} // namespace

QByteArray looseObjectIndex(QList<SyntheticObject> objects, Md5 &name)
{
    // The same blocks, TOC and footer as an archive index, with entries of a
    // key and a 4-byte size: 204 to a 4 KiB block, 16 bytes of padding, as
    // in Blizzard's loose-object index (measured).
    std::sort(objects.begin(), objects.end(), [](const SyntheticObject &a, const SyntheticObject &b) { return a.encodingKey < b.encodingKey; });
    constexpr qsizetype blockSize = 4096;
    constexpr qsizetype perBlock = blockSize / 20;
    QList<QByteArray> blocks;
    QList<Md5> lastKeys;
    for (qsizetype i = 0; i < objects.size(); i += perBlock) {
        QByteArray block;
        for (qsizetype n = i; n < std::min(objects.size(), i + perBlock); ++n) {
            appendKey(block, objects.at(n).encodingKey);
            appendBe(block, objects.at(n).encodedSize, 4);
        }
        lastKeys.append(objects.at(std::min(objects.size(), i + perBlock) - 1).encodingKey);
        blocks.append(block + QByteArray(blockSize - block.size(), '\0'));
    }
    QByteArray toc;
    for (const Md5 &key : std::as_const(lastKeys))
        appendKey(toc, key);
    for (const QByteArray &block : std::as_const(blocks))
        toc += QByteArray(reinterpret_cast<const char *>(md5Of(block).data()), 8);
    QByteArray footer(reinterpret_cast<const char *>(md5Of(toc).data()), 8);
    // Version 1, two reserved zeros, 4 KiB blocks, no offset, 4-byte sizes,
    // 16-byte keys, 8-byte hashes, then the count (little-endian).
    footer += QByteArray("\x01\x00\x00\x04\x00\x04\x10\x08", 8);
    const quint32 count = quint32(objects.size());
    for (int i = 0; i < 4; ++i)
        footer.append(static_cast<char>((count >> (8 * i)) & 0xff));
    const QByteArray checked = footer.sliced(8) + QByteArray(8, '\0');
    footer += QByteArray(reinterpret_cast<const char *>(md5Of(checked).data()), 8);
    QByteArray out;
    for (const QByteArray &block : std::as_const(blocks))
        out += block;
    out += toc + footer;
    name = md5Of(footer);
    return out;
}

QByteArray blteOf(const QByteArray &content, qsizetype chunkSize)
{
    QByteArray table, body;
    quint32 count = 0;
    for (qsizetype at = 0; at < content.size() || count == 0; at += chunkSize) {
        const QByteArray part = content.mid(at, chunkSize);
        QByteArray chunk;
        if (count % 2 == 1) {
            uLongf bound = compressBound(uLong(part.size()));
            QByteArray z(qsizetype(bound), Qt::Uninitialized);
            compress2(reinterpret_cast<Bytef *>(z.data()), &bound, reinterpret_cast<const Bytef *>(part.constData()), uLong(part.size()), 6);
            z.resize(qsizetype(bound));
            chunk = QByteArray(1, 'Z') + z;
        } else {
            chunk = QByteArray(1, 'N') + part;
        }
        appendBe(table, quint64(chunk.size()), 4);
        appendBe(table, quint64(part.size()), 4);
        appendKey(table, md5Of(chunk));
        body += chunk;
        ++count;
        if (at + chunkSize >= content.size())
            break;
    }
    QByteArray header("BLTE");
    appendBe(header, quint64(12 + table.size()), 4);
    header.append('\x0f');
    appendBe(header, count, 3);
    return header + table + body;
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
    SyntheticBuild build;
    build.versionsName = versionsName;
    build.buildId = buildId;
    build.files = files;

    // Every distinct content, with an earlier build's place where it had one.
    std::map<Md5, SyntheticObject> byContent;
    QList<SyntheticObject> newArchive;
    QByteArray archiveBody;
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
        object.encoded = blteOf(file.content);
        object.encodingKey = blteKey(object.encoded);
        object.contentSize = quint64(file.content.size());
        object.encodedSize = quint64(object.encoded.size());
        object.loose = file.loose;
        if (file.loose) {
            object.path = dataPath(object.encodingKey);
        } else {
            object.offset = quint64(archiveBody.size());
            archiveBody += object.encoded;
            // A few filler bytes between members, as between unrelated
            // objects of a real archive.
            archiveBody += QByteArray(7, '\xee');
            newArchive.append(object);
        }
        byContent.emplace(key, object);
    }

    QList<Md5> archives;
    QByteArray cdnSizes;
    // An earlier build's loose-object index is not an archive's.
    const QByteArray earlierFileIndex = earlier && earlier->fileIndex ? dataPath(*earlier->fileIndex, u".index") : QByteArray();
    if (earlier) {
        for (auto it = earlier->whole.cbegin(); it != earlier->whole.cend(); ++it)
            if (it.key().endsWith(".index") && it.key() != earlierFileIndex)
                build.whole.insert(it.key(), it.value());
        build.archives = earlier->archives;
    }
    if (!newArchive.isEmpty()) {
        Md5 name{};
        const QByteArray index = archiveIndex(newArchive, name);
        build.whole.insert(dataPath(name, u".index"), index);
        build.archives.insert(dataPath(name), archiveBody);
        for (auto &[key, object] : byContent)
            if (!object.loose && object.path.isEmpty())
                object.path = dataPath(name);
    }
    // The CDN config lists every archive, the earlier ones first.
    for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
        if (it.key().endsWith(".index")) {
            const QByteArray name = it.key().mid(it.key().lastIndexOf('/') + 1).chopped(6);
            archives.append(*md5FromHex(QString::fromLatin1(name)));
        }
    std::sort(archives.begin(), archives.end());

    QList<SyntheticObject> loose;
    for (auto &[key, object] : byContent) {
        build.objects.insert(toHex(key), object);
        if (object.loose) {
            build.whole.insert(object.path, object.encoded);
            loose.append(object);
        }
    }
    // After the archive list is taken from the .index paths above.
    QByteArray fileIndexLines;
    if (withFileIndex && !loose.isEmpty()) {
        Md5 name{};
        const QByteArray index = looseObjectIndex(loose, name);
        build.fileIndex = name;
        build.whole.insert(dataPath(name, u".index"), index);
        fileIndexLines = "file-index = " + hex(name) + "\nfile-index-size = " + QByteArray::number(index.size()) + "\n";
    }

    const QByteArray encoding = encodingTable(byContent);
    const QByteArray encodingBlte = blteOf(encoding, 16384);
    const QByteArray install = installManifest(files);
    const QByteArray installBlte = blteOf(install, 16384);
    const Md5 encodingKey = blteKey(encodingBlte), installKey = blteKey(installBlte);
    build.whole.insert(dataPath(encodingKey), encodingBlte);
    build.whole.insert(dataPath(installKey), installBlte);

    QByteArray buildConfig = "# Build Configuration\n\nroot = " + hex(md5Of("root " + versionsName.toLatin1())) + "\ninstall = "
                             + hex(md5Of(install)) + " " + hex(installKey) + "\ninstall-size = " + QByteArray::number(install.size()) + " "
                             + QByteArray::number(installBlte.size()) + "\nencoding = " + hex(md5Of(encoding)) + " " + hex(encodingKey)
                             + "\nencoding-size = " + QByteArray::number(encoding.size()) + " " + QByteArray::number(encodingBlte.size())
                             + "\nbuild-name = " + versionsName.toLatin1() + "\nbuild-product = Hearthstone\nbuild-uid = hsb\n";
    QByteArray archiveList, sizeList;
    for (const Md5 &archive : std::as_const(archives)) {
        archiveList += (archiveList.isEmpty() ? "" : " ") + hex(archive);
        sizeList += (sizeList.isEmpty() ? "" : " ") + QByteArray::number(build.whole.value(dataPath(archive, u".index")).size());
    }
    QByteArray cdnConfig = "# CDN Configuration\n\narchives = " + archiveList + "\narchives-index-size = " + sizeList + "\n" + fileIndexLines;
    build.buildConfig = md5Of(buildConfig);
    build.cdnConfig = md5Of(cdnConfig);
    build.whole.insert(configPath(build.buildConfig), buildConfig);
    build.whole.insert(configPath(build.cdnConfig), cdnConfig);

    build.whole.insert("/hsb/versions", "Region!STRING:0|BuildConfig!HEX:16|CDNConfig!HEX:16|KeyRing!HEX:16|BuildId!DEC:4|"
                                        "VersionsName!String:0|ProductConfig!HEX:16\n## seqn = "
                                            + QByteArray::number(buildId) + "\neu|" + hex(build.buildConfig) + "|" + hex(build.cdnConfig) + "||"
                                            + QByteArray::number(buildId) + "|" + versionsName.toLatin1() + "|\nus|" + hex(build.buildConfig)
                                            + "|" + hex(build.cdnConfig) + "||" + QByteArray::number(buildId) + "|"
                                            + versionsName.toLatin1() + "|\n");
    build.whole.insert("/hsb/cdns", "Name!STRING:0|Path!STRING:0|Hosts!STRING:0|Servers!STRING:0|ConfigPath!STRING:0\n## seqn = 1\n"
                                    "eu|tpr/hs|cdn.invalid|http://cdn.invalid/?maxhosts=4|tpr/configs/data\n"
                                    "us|tpr/hs|cdn.invalid|http://cdn.invalid/?maxhosts=4|tpr/configs/data\n");
    return build;
}

void serveBuild(TestServer &server, const SyntheticBuild &build)
{
    for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
        server.route(it.key(), Script{.body = it.value()});
    for (auto it = build.archives.cbegin(); it != build.archives.cend(); ++it)
        server.route(it.key(), Script{.body = it.value()});
}

ContentTraffic contentTraffic(const TestServer &server, const SyntheticBuild &build, const QList<QByteArray> &paths)
{
    ContentTraffic traffic;
    for (const QByteArray &path : paths) {
        for (const Hit &hit : server.hits(path)) {
            ++traffic.requests;
            if (hit.range.startsWith("bytes=")) {
                const QList<QByteArray> parts = hit.range.mid(6).split('-');
                traffic.bytes += parts.at(1).toLongLong() - parts.at(0).toLongLong() + 1;
            } else {
                traffic.bytes += build.whole.value(path, build.archives.value(path)).size();
            }
        }
    }
    return traffic;
}

QByteArray icnsWith(const QByteArray &png)
{
    QByteArray elements;
    const QByteArray other = "small icon bytes";
    elements += "is32";
    appendBe(elements, quint64(8 + other.size()), 4);
    elements += other;
    elements += "ic08";
    appendBe(elements, quint64(8 + png.size()), 4);
    elements += png;
    QByteArray out("icns");
    appendBe(out, quint64(8 + elements.size()), 4);
    return out + elements;
}

// --- a minimal managed assembly (ECMA-335 partition II) -----------------------

namespace {

void putLe(QByteArray &out, qint64 offset, quint64 value, int width)
{
    for (int i = 0; i < width; ++i)
        out[offset + i] = char((value >> (8 * i)) & 0xff);
}

void appendLe(QByteArray &out, quint64 value, int width)
{
    for (int i = 0; i < width; ++i)
        out.append(char((value >> (8 * i)) & 0xff));
}

void padTo(QByteArray &out, qsizetype alignment)
{
    while (out.size() % alignment != 0)
        out.append('\0');
}

} // namespace

QByteArray managedAssembly(const QList<SyntheticImport> &imports, int padding)
{
    // #Strings (24.2.3): index 0 is the empty string.
    QByteArray strings(1, '\0');
    QHash<QByteArray, quint32> stringIndex;
    auto string = [&](const QByteArray &text) -> quint32 {
        if (text.isEmpty())
            return 0;
        if (const auto it = stringIndex.constFind(text); it != stringIndex.cend())
            return *it;
        const auto at = quint32(strings.size());
        strings += text;
        strings += '\0';
        stringIndex.insert(text, at);
        return at;
    };
    QList<QByteArray> modules;
    for (const SyntheticImport &import : imports)
        if (!modules.contains(import.module))
            modules.append(import.module);

    // #~ (24.2.6): every index is 2 bytes (HeapSizes 0, small tables).
    const quint64 valid = (quint64(1) << 0x00) | (quint64(1) << 0x02) | (imports.isEmpty() ? 0 : (quint64(1) << 0x06))
                          | (modules.isEmpty() ? 0 : (quint64(1) << 0x1A)) | (imports.isEmpty() ? 0 : (quint64(1) << 0x1C));
    QByteArray tables;
    appendLe(tables, 0, 4);    // reserved
    tables += char(2);         // MajorVersion
    tables += char(0);         // MinorVersion
    tables += char(0);         // HeapSizes
    tables += char(1);         // reserved
    appendLe(tables, valid, 8);
    appendLe(tables, 0, 8);    // Sorted
    appendLe(tables, 1, 4);    // Module rows
    appendLe(tables, 1, 4);    // TypeDef rows
    if (!imports.isEmpty())
        appendLe(tables, quint64(imports.size()), 4); // MethodDef rows
    if (!modules.isEmpty())
        appendLe(tables, quint64(modules.size()), 4); // ModuleRef rows
    if (!imports.isEmpty())
        appendLe(tables, quint64(imports.size()), 4); // ImplMap rows
    // Module (22.30): Generation, Name, Mvid, EncId, EncBaseId.
    appendLe(tables, 0, 2);
    appendLe(tables, string("Synthetic.dll"), 2);
    appendLe(tables, 0, 2);
    appendLe(tables, 0, 2);
    appendLe(tables, 0, 2);
    // TypeDef (22.37): Flags, TypeName, TypeNamespace, Extends, FieldList, MethodList.
    appendLe(tables, 0x00100081, 4);
    appendLe(tables, string("NativeMethods"), 2);
    appendLe(tables, string("Synthetic"), 2);
    appendLe(tables, 0, 2);
    appendLe(tables, 1, 2);
    appendLe(tables, 1, 2);
    // MethodDef (22.26): RVA, ImplFlags, Flags, Name, Signature, ParamList.
    for (qsizetype i = 0; i < imports.size(); ++i) {
        appendLe(tables, 0, 4);
        appendLe(tables, 0x0080, 2);  // PreserveSig
        appendLe(tables, 0x2096, 2);  // Static | HideBySig | PinvokeImpl | Assembly
        appendLe(tables, string("Call" + QByteArray::number(i)), 2);
        appendLe(tables, 0, 2);
        appendLe(tables, 1, 2);
    }
    // ModuleRef (22.31): Name.
    for (const QByteArray &module : std::as_const(modules))
        appendLe(tables, string(module), 2);
    // ImplMap (22.22): MappingFlags, MemberForwarded (tag 1 = MethodDef),
    // ImportName, ImportScope.
    for (qsizetype i = 0; i < imports.size(); ++i) {
        appendLe(tables, 0x0100, 2);  // CallConvWinapi
        appendLe(tables, (quint64(i + 1) << 1) | 1, 2);
        appendLe(tables, string(imports.at(i).entryPoint), 2);
        appendLe(tables, quint64(modules.indexOf(imports.at(i).module) + 1), 2);
    }
    padTo(tables, 4);
    padTo(strings, 4);

    // The metadata root (24.2.1) and its two stream headers (24.2.2).
    const QByteArray version("v4.0.30319\0\0", 12);
    QByteArray root;
    appendLe(root, 0x424A5342, 4);  // "BSJB"
    appendLe(root, 1, 2);
    appendLe(root, 1, 2);
    appendLe(root, 0, 4);
    appendLe(root, quint64(version.size()), 4);
    root += version;
    appendLe(root, 0, 2);  // Flags
    appendLe(root, 2, 2);  // Streams
    const QByteArray tildeName("#~\0\0", 4), stringsName("#Strings\0\0\0\0", 12);
    const qsizetype headers = root.size() + 8 + tildeName.size() + 8 + stringsName.size();
    appendLe(root, quint64(headers), 4);
    appendLe(root, quint64(tables.size()), 4);
    root += tildeName;
    appendLe(root, quint64(headers + tables.size()), 4);
    appendLe(root, quint64(strings.size()), 4);
    root += stringsName;
    const QByteArray metadata = root + tables + strings;

    // The CLI header (25.3.3), 72 bytes, first in the one section.
    constexpr quint32 sectionRva = 0x2000;
    constexpr quint32 fileAlignment = 0x200;
    QByteArray cli(72, '\0');
    putLe(cli, 0, 72, 4);                  // cb
    putLe(cli, 4, 2, 2);                   // MajorRuntimeVersion
    putLe(cli, 6, 5, 2);                   // MinorRuntimeVersion
    putLe(cli, 8, sectionRva + 72, 4);     // MetaData RVA
    putLe(cli, 12, quint64(metadata.size()), 4);
    putLe(cli, 16, 1, 4);                  // Flags: ILONLY
    QByteArray section = cli + metadata + QByteArray(padding, 'p');
    const auto virtualSize = quint32(section.size());
    padTo(section, fileAlignment);

    // The headers (25.2): MS-DOS stub, PE signature, COFF header, the PE32
    // optional header with 16 data directories, one section header.
    QByteArray image(0x80, '\0');
    image[0] = 'M';
    image[1] = 'Z';
    putLe(image, 0x3c, 0x80, 4);  // lfanew
    image += QByteArray("PE\0\0", 4);
    appendLe(image, 0x014c, 2);   // Machine: i386
    appendLe(image, 1, 2);        // NumberOfSections
    appendLe(image, 0, 4);
    appendLe(image, 0, 4);
    appendLe(image, 0, 4);
    appendLe(image, 0xe0, 2);     // SizeOfOptionalHeader
    appendLe(image, 0x2102, 2);   // Characteristics: executable, 32-bit, DLL
    QByteArray optional(0xe0, '\0');
    putLe(optional, 0, 0x10b, 2);                       // PE32
    putLe(optional, 4, section.size(), 4);              // SizeOfCode
    putLe(optional, 20, sectionRva, 4);                 // BaseOfCode
    putLe(optional, 28, 0x400000, 4);                   // ImageBase
    putLe(optional, 32, 0x2000, 4);                     // SectionAlignment
    putLe(optional, 36, fileAlignment, 4);              // FileAlignment
    putLe(optional, 40, 4, 2);                          // OS major
    putLe(optional, 48, 4, 2);                          // Subsystem major
    putLe(optional, 56, sectionRva + 0x2000 * ((virtualSize + 0x1fff) / 0x2000), 4); // SizeOfImage
    putLe(optional, 60, fileAlignment, 4);              // SizeOfHeaders
    putLe(optional, 68, 3, 2);                          // Subsystem: console
    putLe(optional, 92, 16, 4);                         // NumberOfRvaAndSizes
    putLe(optional, 96 + 14 * 8, sectionRva, 4);        // CLI header RVA
    putLe(optional, 96 + 14 * 8 + 4, 72, 4);            // and size
    image += optional;
    QByteArray header(40, '\0');
    header.replace(0, 5, ".text");
    putLe(header, 8, virtualSize, 4);
    putLe(header, 12, sectionRva, 4);
    putLe(header, 16, quint64(section.size()), 4);
    putLe(header, 20, fileAlignment, 4);
    putLe(header, 36, 0x60000020, 4);                   // code, execute, read
    image += header;
    padTo(image, fileAlignment);
    return image + section;
}

QString builtStandIns()
{
    const QString given = qEnvironmentVariable("TAVERN_STUBS_DIR");
    if (!given.isEmpty())
        return given;
    const QString built = QStringLiteral(TAVERN_BUILD_ROOT "/stubs");
    return QFileInfo::exists(built + QStringLiteral("/manifest.json")) ? built : QString();
}

std::optional<SyntheticImport> coveredImport(const QString &standInsDir)
{
    QFile file(standInsDir + QStringLiteral("/manifest.json"));
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QJsonObject libraries = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("libraries")).toObject();
    QStringList names = libraries.keys();
    names.sort();
    for (const QString &name : names) {
        const QJsonObject library = libraries.value(name).toObject();
        const QJsonArray modules = library.value(QStringLiteral("modules")).toArray();
        const QStringList exports = library.value(QStringLiteral("exports")).toObject().keys();
        if (!modules.isEmpty() && !exports.isEmpty())
            return SyntheticImport{modules.first().toString().toUtf8(), exports.first().toUtf8()};
    }
    return std::nullopt;
}

} // namespace tavern::test
