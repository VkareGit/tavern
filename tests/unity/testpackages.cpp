// SPDX-License-Identifier: GPL-3.0-or-later
#include "testpackages.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <zlib.h>

#include <algorithm>
#include <vector>

namespace tavern::test {

namespace {

void putU32be(QByteArray &out, quint32 v)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.append(char((v >> shift) & 0xff));
}
void putU64be(QByteArray &out, quint64 v)
{
    for (int shift = 56; shift >= 0; shift -= 8)
        out.append(char((v >> shift) & 0xff));
}
void putU16be(QByteArray &out, quint16 v)
{
    out.append(char(v >> 8));
    out.append(char(v & 0xff));
}
void putLe(QByteArray &out, quint64 v, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out.append(char((v >> (8 * i)) & 0xff));
}

QByteArray octal(quint64 value, int width) { return QByteArray::number(value, 8).rightJustified(width, '0'); }

QByteArray rawDeflate(const QByteArray &data)
{
    z_stream stream{};
    deflateInit2(&stream, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    QByteArray out(qsizetype(deflateBound(&stream, uLong(data.size()))), Qt::Uninitialized);
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
    stream.avail_in = uInt(data.size());
    stream.next_out = reinterpret_cast<Bytef *>(out.data());
    stream.avail_out = uInt(out.size());
    deflate(&stream, Z_FINISH);
    out.resize(qsizetype(stream.total_out));
    deflateEnd(&stream);
    return out;
}

} // namespace

QByteArray serializedFile(const QByteArray &version, qint64 fileSize, quint32 format, quint32 platform, quint8 endianness,
                          qint64 declaredSize)
{
    QByteArray out;
    putU32be(out, 0);
    putU32be(out, 0);
    putU32be(out, format);
    putU32be(out, 0);
    out.append(char(endianness));
    out.append(3, '\0');
    const qint64 size = std::max<qint64>(fileSize, 48 + version.size() + 1 + 4);
    // The real file: metadata 0x4bd, data at 0x4f0; both kept inside a
    // smaller file.
    putU32be(out, quint32(std::min<qint64>(0x4bd, size)));
    putU64be(out, quint64(declaredSize >= 0 ? declaredSize : size));
    putU64be(out, 0x4f0 < size ? 0x4f0 : quint64(size));
    putU64be(out, 0);
    out.append(version);
    out.append('\0');
    putLe(out, platform, 4);
    out.append(size - out.size(), '\0');
    return out;
}

bool writeGameVersion(const QString &gameDir, const QByteArray &version)
{
    const QString data = gameDir + QStringLiteral("/Bin/Hearthstone_Data");
    if (!QDir().mkpath(data))
        return false;
    for (const char *name : {"globalgamemanagers", "level0"}) {
        QFile file(data + QLatin1Char('/') + QLatin1String(name));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        const QByteArray bytes = serializedFile(version, 1552);
        if (file.write(bytes) != bytes.size())
            return false;
    }
    return true;
}

namespace {

QByteArray odcHeaderOf(const CpioItem &item, qint64 nameSize, qint64 fileSize)
{
    QByteArray out("070707");
    out += octal(0, 6);          // dev
    out += octal(item.ino, 6);   // ino
    out += octal(item.mode, 6);  // mode
    out += octal(item.uid, 6);   // uid
    out += octal(item.gid, 6);   // gid
    out += octal(item.nlink, 6); // nlink
    out += octal(0, 6);          // rdev
    out += octal(item.mtime, 11);
    out += octal(quint64(nameSize), 6);
    out += octal(quint64(fileSize), 11);
    return out;
}

} // namespace

QByteArray odcHeader(quint32 mode, quint32 nlink, qint64 nameSize, qint64 fileSize)
{
    CpioItem item;
    item.mode = mode;
    item.nlink = nlink;
    return odcHeaderOf(item, nameSize, fileSize);
}

QByteArray cpioOdc(const QList<CpioItem> &items, bool trailer)
{
    QByteArray out;
    for (const CpioItem &item : items) {
        out += odcHeaderOf(item, item.name.size() + 1, item.data.size());
        out += item.name;
        out += '\0';
        out += item.data;
    }
    if (trailer) {
        CpioItem end{"TRAILER!!!", 0};
        end.ino = quint32(items.size());
        end.mtime = 0;
        out += odcHeaderOf(end, 11, 0);
        out += QByteArray("TRAILER!!!", 11);
        out.append((512 - out.size() % 512) % 512, '\0');
    }
    return out;
}

QList<CpioItem> payloadHeadItems()
{
    // A made-up module list where the real payload has its own.
    QByteArray modules = "[\n";
    for (int i = 0; i < 60; ++i)
        modules += "  {\"id\": \"module-" + QByteArray::number(i) + "\", \"name\": \"Generated module " + QByteArray::number(i)
            + "\", \"visible\": " + (i % 3 ? "true" : "false") + "},\n";
    modules += "]\n";
    const QByteArray pram = "./Tools/Pram/";
    QByteArray deep = "./Tools/Pram";
    while (deep.size() < 190)
        deep += "/nested-directory";
    QByteArray deeper = deep;
    while (deeper.size() < 890)
        deeper += "/a-much-longer-directory-name";
    QList<CpioItem> items{
        {".", 040755, {}, 12, 0, 015151675640},
        {"./modules.asset", 0100644, modules, 1, 1, 015151672074},
        {"./Tools", 040755, {}, 4, 2, 015151675640},
        {"./Tools/Pram", 040755, {}, 13, 3, 015151675640},
        {pram + "pram-helper", 0104755, QByteArray("#!/bin/sh\nexit 0\n"), 1, 4, 015151672000},
        {pram + "read-only.txt", 0100444, QByteArray("read only\n").repeated(30), 1, 5, 015151672001},
        {pram + "private", 0100600, QByteArray("private\n"), 1, 6, 015151672002, 501, 20},
        {pram + "empty", 0100644, {}, 1, 7, 015151672003},
        {pram + "shared", 041777, {}, 2, 8, 015151672004},
        {pram + "current", 0120755, QByteArray("pram-helper"), 1, 9, 015151672005},
        {pram + "linked-a", 0100644, QByteArray("one inode, two names\n"), 2, 10, 015151672006},
        {pram + "linked-b", 0100644, QByteArray("one inode, two names\n"), 2, 10, 015151672006},
        {pram + "fifo", 010600, {}, 1, 11, 015151672007, 501, 20},
        {deep, 040700, {}, 2, 12, 015151672010},
        {deep + "/file", 0100640, QByteArray("at the end of a long name\n"), 1, 13, 015151672011, 501, 20},
        {deeper, 0100755, QByteArray("at the end of a very long name\n").repeated(200), 1, 14, 015151672012},
    };
    return items;
}

QByteArray payloadHead() { return cpioOdc(payloadHeadItems()); }

QByteArray playerContent(const QByteArray &tag, int index)
{
    // Different lengths per file, and long enough to span several inflate
    // output buffers for one of them.
    QByteArray content = "player file " + QByteArray::number(index) + " of " + tag + "\n";
    return content.repeated(index == 1 ? 40000 : 3 + index);
}

QList<CpioItem> playerItems(const QByteArray &tag)
{
    const QByteArray v = "./Variations/linux64_player_nondevelopment_mono/";
    const QByteArray dev = "./Variations/linux64_player_development_mono/";
    const char *files[] = {"LinuxPlayer",
                           "UnityPlayer.so",
                           "Data/MonoBleedingEdge/etc/mono/config",
                           "Data/MonoBleedingEdge/x86_64/libmonobdwgc-2.0.so",
                           "Data/MonoBleedingEdge/x86_64/libmono-native.so",
                           "Data/MonoBleedingEdge/x86_64/libMonoPosixHelper.so"};
    const quint32 modes[] = {0100755, 0100755, 0100644, 0100755, 0100755, 0100755};
    QList<CpioItem> items;
    items.append({".", 040755});
    items.append({"./modules.asset", 0100644, "not the player"});
    items.append({"./Variations", 040755});
    items.append({v.chopped(1), 040755});
    for (int i = 0; i < 6; ++i)
        items.append({v + files[i], modes[i], playerContent(tag, i)});
    items.append({v + "Data/Managed/mscorlib.dll", 0100644, "the game has its own"});
    items.append({v + "LinuxPlayer_s.debug", 0100644, "symbols"});
    items.append({v + "libdecor-0.so.0", 0120777, "libdecor-0.so.0.100.2"});
    for (int i = 0; i < 6; ++i)
        items.append({dev + files[i], modes[i], "development " + playerContent(tag, i)});
    return items;
}

QByteArray gzipOf(const QByteArray &data, quint8 flags)
{
    QByteArray out;
    out.append(char(0x1f));
    out.append(char(0x8b));
    out.append(char(8));
    out.append(char(flags));
    putLe(out, 0, 4); // mtime
    out.append(char(0));
    out.append(char(3)); // OS: Unix
    if (flags & 0x04) {
        putLe(out, 5, 2);
        out.append("extra", 5);
    }
    if (flags & 0x08)
        out.append("Payload", 8);
    if (flags & 0x10)
        out.append("a comment", 10);
    if (flags & 0x02) {
        const auto crc = crc32(0, reinterpret_cast<const Bytef *>(out.constData()), uInt(out.size()));
        putLe(out, crc & 0xffff, 2);
    }
    out += rawDeflate(data);
    putLe(out, crc32(0, reinterpret_cast<const Bytef *>(data.constData()), uInt(data.size())), 4);
    putLe(out, quint64(data.size()) & 0xffffffffu, 4);
    return out;
}

QByteArray zlibOf(const QByteArray &data)
{
    uLongf length = compressBound(uLong(data.size()));
    QByteArray out(qsizetype(length), Qt::Uninitialized);
    compress2(reinterpret_cast<Bytef *>(out.data()), &length, reinterpret_cast<const Bytef *>(data.constData()),
              uLong(data.size()), 9);
    out.resize(qsizetype(length));
    return out;
}

QByteArray sha1Hex(const QByteArray &data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex(); }

QByteArray xarTocXml(qint64 payloadLength, const QByteArray &payloadSha1Hex)
{
    // The real TOC's shape in brief (unityPackage() has it in full):
    // repeated <name>, the name after <data>, a sibling top-level file.
    const QByteArray length = QByteArray::number(payloadLength);
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<xar>\n <toc>\n"
           "  <creation-time>2026-03-04T00:25:12</creation-time>\n"
           "  <checksum style=\"sha1\"><offset>0</offset><size>20</size></checksum>\n"
           "  <file id=\"9\"><data><length>3</length><offset>20</offset><size>3</size>"
           "<encoding style=\"application/octet-stream\"/></data><type>file</type><name>Distribution</name></file>\n"
           "  <file id=\"1\"><type>directory</type><name>TargetSupport.pkg.tmp</name><name>TargetSupport.pkg.tmp</name>\n"
           "   <file id=\"3\"><data><length>"
        + length
        + "</length><encoding style=\"application/octet-stream\"/><offset>20</offset><size>" + length
        + "</size><extracted-checksum style=\"sha1\">" + payloadSha1Hex
        + "</extracted-checksum><archived-checksum style=\"sha1\">" + payloadSha1Hex
        + "</archived-checksum></data><mode>0644</mode><type>file</type><name>Payload</name><name>Payload</name>"
          "<name>Payload</name></file>\n"
          "  </file>\n </toc>\n</xar>\n";
}

QByteArray xarFile(const QByteArray &tocXml, const QByteArray &heapRest, quint32 algorithm)
{
    const QByteArray toc = zlibOf(tocXml);
    QByteArray out("xar!");
    putU16be(out, 28);
    putU16be(out, 1);
    putU64be(out, quint64(toc.size()));
    putU64be(out, quint64(tocXml.size()));
    putU32be(out, algorithm);
    out += toc;
    out += QCryptographicHash::hash(toc, QCryptographicHash::Sha1);
    out += heapRest;
    return out;
}

namespace {

// Bytes that look like nothing: SHA-1 blocks of a counter and a label,
// the same on every run.
QByteArray madeUpBytes(const QByteArray &label, qsizetype size)
{
    QByteArray out;
    for (quint32 block = 0; out.size() < size; ++block)
        out += QCryptographicHash::hash(label + QByteArray::number(block), QCryptographicHash::Sha1);
    out.truncate(size);
    return out;
}

// A made-up certificate as the real TOC carries one: base64 in lines of 76.
QByteArray madeUpCertificate(const QByteArray &label, qsizetype size)
{
    const QByteArray text = madeUpBytes("certificate " + label, size).toBase64();
    QByteArray out;
    for (qsizetype at = 0; at < text.size(); at += 76)
        out += (at ? "\n" : "") + text.mid(at, 76);
    return out;
}

QByteArray signatureBlock(const QByteArray &element, const QByteArray &style, quint64 offset, qint64 size)
{
    QByteArray out = "  <" + element + " style=\"" + style + "\">\n   <offset>" + QByteArray::number(offset) + "</offset>\n   <size>"
        + QByteArray::number(size)
        + "</size>\n   <KeyInfo xmlns=\"http://www.w3.org/2000/09/xmldsig#\">\n    <X509Data>\n";
    for (const char *who : {"leaf", "intermediate", "root"})
        out += "     <X509Certificate>" + madeUpCertificate(who, 900 + 300 * qsizetype(qstrlen(who))) + "</X509Certificate>\n";
    return out + "    </X509Data>\n   </KeyInfo>\n  </" + element + ">\n";
}

// The metadata elements of a real <file>, all skipped by the reader.
QByteArray fileMetadata(const QByteArray &indent, quint32 inode, bool finder, bool directory)
{
    const QByteArray time = directory ? "1970-01-01T00:00:00Z" : "2026-01-02T03:04:05Z";
    QByteArray out;
    if (finder)
        out += indent + "<FinderCreateTime>\n" + indent + " <nanoseconds>0</nanoseconds>\n" + indent + " <time>1900-01-00T00:00:"
            + QByteArray::number(inode % 60).rightJustified(2, '0') + "</time>\n" + indent + "</FinderCreateTime>\n";
    out += indent + "<ctime>" + time + "</ctime>\n" + indent + "<mtime>" + time + "</mtime>\n" + indent + "<atime>" + time
        + "</atime>\n";
    out += directory ? indent + "<group>wheel</group>\n" + indent + "<gid>0</gid>\n" + indent + "<user>root</user>\n" + indent
            + "<uid>0</uid>\n" + indent + "<mode>0700</mode>\n" + indent + "<deviceno>0</deviceno>\n" + indent + "<inode>0</inode>\n"
                     : indent + "<group>staff</group>\n" + indent + "<gid>20</gid>\n" + indent + "<user>builder</user>\n" + indent
            + "<uid>501</uid>\n" + indent + "<mode>0644</mode>\n" + indent + "<deviceno>16777220</deviceno>\n" + indent + "<inode>"
            + QByteArray::number(inode) + "</inode>\n";
    return out;
}

struct HeapFile {
    int id;
    QByteArray name;
    int names;
    QByteArray content;
    bool zlib;
    bool finder;
    // The real TOC lists a <data>'s children in more than one order.
    bool encodingAfterLength;
    quint64 offset = 0;
    QByteArray stored{};
};

QByteArray fileElement(const QByteArray &indent, const HeapFile &file)
{
    const QByteArray in = indent + " ";
    const QByteArray encoding = in + " <encoding style=\"" + (file.zlib ? "application/x-gzip" : "application/octet-stream") + "\"/>\n";
    QByteArray data = in + "<data>\n" + in + " <length>" + QByteArray::number(file.stored.size()) + "</length>\n";
    data += file.encodingAfterLength ? encoding : QByteArray();
    data += in + " <offset>" + QByteArray::number(file.offset) + "</offset>\n" + in + " <size>"
        + QByteArray::number(file.content.size()) + "</size>\n";
    data += file.encodingAfterLength ? QByteArray() : encoding;
    data += in + " <extracted-checksum style=\"sha1\">" + sha1Hex(file.content) + "</extracted-checksum>\n" + in
        + " <archived-checksum style=\"sha1\">" + sha1Hex(file.stored) + "</archived-checksum>\n" + in + "</data>\n";
    QByteArray out = indent + "<file id=\"" + QByteArray::number(file.id) + "\">\n" + data;
    if (file.finder)
        out += fileMetadata(in, quint32(900000 + file.id), true, false);
    out += in + "<type>file</type>\n";
    for (int i = 0; i < file.names; ++i)
        out += in + "<name>" + file.name + "</name>\n";
    return out + indent + "</file>\n";
}

QByteArray directoryOpen(const QByteArray &indent, int id, const QByteArray &name)
{
    return indent + "<file id=\"" + QByteArray::number(id) + "\">\n" + fileMetadata(indent + " ", 0, false, true) + indent
        + " <type>directory</type>\n" + indent + " <name>" + name + "</name>\n" + indent + " <name>" + name + "</name>\n";
}

} // namespace

UnityPackage unityPackage(const QByteArray &payload)
{
    // Heap order as in the real package: TOC checksum, the two signatures,
    // then Bom, Payload, Scripts, PackageInfo, the two Resources files,
    // Distribution and the top-level file.
    constexpr qint64 rsaSize = 256;
    constexpr qint64 cmsSize = 1024;
    const QByteArray distribution = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<installer-gui-script minSpecVersion=\"1\">\n"
                                    " <title>Generated package</title>\n</installer-gui-script>\n";
    std::vector<HeapFile> heap{
        {2, "Bom", 3, madeUpBytes("bill of materials", 6000).toHex(), true, true, false},
        {3, "Payload", 3, payload, false, true, true},
        {4, "Scripts", 3, madeUpBytes("scripts", 300), false, true, true},
        {5, "PackageInfo", 3, "<pkg-info format-version=\"2\" identifier=\"generated.package\" version=\"0\"/>\n", true, false, false},
        {7, "background.tiff", 2, madeUpBytes("background", 2000).repeated(4), true, false, false},
        {8, "Welcome.rtf", 2, "{\\rtf1 Generated welcome text.}\n", true, false, false},
        {9, "Distribution", 2, distribution, true, false, false},
        {10, "PlugIns", 2, madeUpBytes("plug-ins", 700), false, true, true},
    };
    quint64 offset = 20 + rsaSize + cmsSize;
    QByteArray heapRest = madeUpBytes("RSA signature", rsaSize) + madeUpBytes("CMS signature", cmsSize);
    for (HeapFile &file : heap) {
        file.stored = file.zlib ? zlibOf(file.content) : file.content;
        file.offset = offset;
        offset += quint64(file.stored.size());
        heapRest += file.stored;
    }
    const auto byId = [&](int id) -> const HeapFile & { return *std::find_if(heap.begin(), heap.end(), [id](const HeapFile &f) { return f.id == id; }); };

    QByteArray xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<xar>\n <toc>\n  <creation-time>2026-01-02T03:04:05</creation-time>\n"
                     "  <checksum style=\"sha1\">\n   <offset>0</offset>\n   <size>20</size>\n  </checksum>\n";
    xml += signatureBlock("signature", "RSA", 20, rsaSize);
    xml += signatureBlock("x-signature", "CMS", 20 + rsaSize, cmsSize);
    xml += fileElement("  ", byId(10));
    xml += fileElement("  ", byId(9));
    xml += directoryOpen("  ", 6, "Resources") + fileElement("   ", byId(7)) + fileElement("   ", byId(8)) + "  </file>\n";
    xml += directoryOpen("  ", 1, "TargetSupport.pkg.tmp");
    for (int id : {2, 3, 4, 5})
        xml += fileElement("   ", byId(id));
    xml += "  </file>\n </toc>\n</xar>\n";

    UnityPackage package;
    package.file = xarFile(xml, heapRest);
    package.tocXml = xml;
    package.tocCompressed = quint64(zlibOf(xml).size());
    package.tocUncompressed = quint64(xml.size());
    package.heapOffset = 28 + package.tocCompressed;
    package.head = package.file.first(qsizetype(package.heapOffset) + 20);
    package.tocFiles = int(heap.size()) + 2;
    package.payloadPath = QStringLiteral("TargetSupport.pkg.tmp/Payload");
    package.payloadOffset = byId(3).offset;
    package.payload = payload;
    package.payloadSha1 = QCryptographicHash::hash(payload, QCryptographicHash::Sha1);
    return package;
}

QByteArray xarPackage(const QByteArray &payload) { return unityPackage(payload).file; }

QByteArray playerPackage(const QList<CpioItem> &items) { return xarPackage(gzipOf(cpioOdc(items))); }

namespace {

QJsonObject byteSize(double value) { return {{QStringLiteral("value"), value}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}; }

// A module of a download with every field the real ones have.
QJsonObject apiModule(const QString &id, const QString &slugBase, const QString &name, const QString &url, const QString &type,
                      double size, const QString &integrity, const QJsonArray &subModules = {}, bool sub = false)
{
    QJsonObject module{{QStringLiteral("id"), id},
                       {QStringLiteral("slug"), slugBase + QLatin1Char('-') + id},
                       {QStringLiteral("name"), name},
                       {QStringLiteral("description"), QStringLiteral("Generated description of ") + name},
                       {QStringLiteral("category"), sub ? QStringLiteral("DEV_TOOL") : QStringLiteral("PLATFORM")},
                       {QStringLiteral("url"), url},
                       {QStringLiteral("type"), type},
                       {QStringLiteral("downloadSize"), byteSize(size)},
                       {QStringLiteral("installedSize"), byteSize(size * 3 - 17)},
                       {QStringLiteral("required"), false},
                       {QStringLiteral("hidden"), sub},
                       {QStringLiteral("preSelected"), false},
                       {QStringLiteral("noHeadlessEditorSupport"), false},
                       {QStringLiteral("integrity"), integrity},
                       {QStringLiteral("subModules"), subModules},
                       {QStringLiteral("destination"), QStringLiteral("{UNITY_PATH}/PlaybackEngines/") + id}};
    if (sub)
        module.insert(QStringLiteral("eula"), QJsonArray{});
    return module;
}

} // namespace

QByteArray apiAnswer(const QString &version, const QString &url, qint64 size, const QByteArray &md5Raw, const QString &revision)
{
    const QString base = QStringLiteral("https://download.example.invalid/") + revision + QLatin1Char('/');
    const QString otherMd5 = QStringLiteral("md5-") + QString::fromLatin1(QCryptographicHash::hash("other", QCryptographicHash::Md5).toBase64());
    auto otherModule = [&](const QString &slugBase, const QString &id, const QString &type, const QJsonArray &subs = {}) {
        return apiModule(id, slugBase, QStringLiteral("Generated ") + id, base + id + (type == u"EXE" ? QStringLiteral(".exe") : QStringLiteral(".pkg")),
                         type, 123456789, otherMd5, subs);
    };
    QJsonArray downloads;
    const struct {
        const char *platform;
        const char *architecture;
        const char *type;
    } editors[] = {{"LINUX", "X86_64", "TAR_XZ"}, {"MAC_OS", "ARM64", "PKG"}, {"MAC_OS", "X86_64", "PKG"},
                   {"WINDOWS", "ARM64", "EXE"}, {"WINDOWS", "X86_64", "EXE"}};
    for (const auto &editor : editors) {
        const QString platform = QLatin1String(editor.platform);
        const QString type = QLatin1String(editor.type);
        const QString slugBase = version + QLatin1Char('-') + platform.toLower() + QLatin1Char('-') + QString::fromLatin1(editor.architecture).toLower();
        const QJsonArray subs{apiModule(QStringLiteral("android-sdk"), slugBase, QStringLiteral("Generated SDK"), base + QStringLiteral("sdk.zip"),
                                        QStringLiteral("ZIP"), 1000, otherMd5, {}, true),
                              apiModule(QStringLiteral("android-ndk"), slugBase, QStringLiteral("Generated NDK"), base + QStringLiteral("ndk.zip"),
                                        QStringLiteral("ZIP"), 2000, otherMd5, {}, true)};
        QJsonArray modules{otherModule(slugBase, QStringLiteral("android"), type, subs), otherModule(slugBase, QStringLiteral("ios"), type),
                           otherModule(slugBase, QStringLiteral("linux-il2cpp"), type)};
        if (platform == u"MAC_OS")
            modules.append(apiModule(QStringLiteral("linux-mono"), slugBase, QStringLiteral("Linux Build Support (Mono)"), url, QStringLiteral("PKG"),
                                     double(size), QStringLiteral("md5-") + QString::fromLatin1(md5Raw.toBase64())));
        else if (platform == u"WINDOWS")
            modules.append(apiModule(QStringLiteral("linux-mono"), slugBase, QStringLiteral("Linux Build Support (Mono)"),
                                     base + QStringLiteral("linux-mono.exe"), QStringLiteral("EXE"), 55555555, otherMd5));
        modules.append(otherModule(slugBase, QStringLiteral("webgl"), type));
        modules.append(otherModule(slugBase, QStringLiteral("documentation"), type));
        downloads.append(QJsonObject{{QStringLiteral("url"), base + QStringLiteral("editor-") + slugBase},
                                     {QStringLiteral("type"), type},
                                     {QStringLiteral("platform"), platform},
                                     {QStringLiteral("architecture"), QLatin1String(editor.architecture)},
                                     {QStringLiteral("downloadSize"), byteSize(2000000000)},
                                     {QStringLiteral("installedSize"), byteSize(6000000000)},
                                     {QStringLiteral("modules"), modules},
                                     {QStringLiteral("integrity"), otherMd5}});
    }
    QJsonArray notices;
    for (int i = 0; i < 3; ++i)
        notices.append(QJsonObject{{QStringLiteral("originalFileName"), QStringLiteral("notice-%1.txt").arg(i)},
                                   {QStringLiteral("url"), base + QStringLiteral("notice-%1.txt").arg(i)},
                                   {QStringLiteral("type"), QStringLiteral("TEXT")}});
    const QJsonObject release{{QStringLiteral("version"), version},
                              {QStringLiteral("releaseDate"), QStringLiteral("2026-01-02T03:04:05.678Z")},
                              {QStringLiteral("releaseNotes"), QJsonObject{{QStringLiteral("url"), base + QStringLiteral("notes.md")},
                                                                           {QStringLiteral("type"), QStringLiteral("MD")}}},
                              {QStringLiteral("downloads"), downloads},
                              {QStringLiteral("skuFamily"), QStringLiteral("CLASSIC")},
                              {QStringLiteral("recommended"), false},
                              {QStringLiteral("unityHubDeepLink"), QStringLiteral("unityhub://") + version + QLatin1Char('/') + revision},
                              {QStringLiteral("shortRevision"), revision},
                              {QStringLiteral("thirdPartyNotices"), notices},
                              {QStringLiteral("stream"), QStringLiteral("LTS")}};
    return QJsonDocument(QJsonObject{{QStringLiteral("offset"), 0},
                                     {QStringLiteral("limit"), 10},
                                     {QStringLiteral("total"), 1},
                                     {QStringLiteral("results"), QJsonArray{release}}})
        .toJson(QJsonDocument::Compact);
}

} // namespace tavern::test
