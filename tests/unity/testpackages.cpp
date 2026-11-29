// SPDX-License-Identifier: GPL-3.0-or-later
#include "testpackages.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <zlib.h>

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

QByteArray odcHeader(quint32 mode, quint32 nlink, qint64 nameSize, qint64 fileSize)
{
    QByteArray out("070707");
    out += octal(0, 6);         // dev
    out += octal(42, 6);        // ino
    out += octal(mode, 6);      // mode
    out += octal(0, 6);         // uid
    out += octal(0, 6);         // gid
    out += octal(nlink, 6);     // nlink
    out += octal(0, 6);         // rdev
    out += octal(015151675640, 11); // mtime
    out += octal(quint64(nameSize), 6);
    out += octal(quint64(fileSize), 11);
    return out;
}

QByteArray cpioOdc(const QList<CpioItem> &items, bool trailer)
{
    QByteArray out;
    for (const CpioItem &item : items) {
        out += odcHeader(item.mode, item.nlink, item.name.size() + 1, item.data.size());
        out += item.name;
        out += '\0';
        out += item.data;
    }
    if (trailer) {
        out += odcHeader(0, 1, 11, 0);
        out += QByteArray("TRAILER!!!", 11);
        out.append((512 - out.size() % 512) % 512, '\0');
    }
    return out;
}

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
    // The shape of the real TOC (tests/unity/data/xar-toc.xml): repeated
    // <name>, the name after <data>, a sibling top-level file.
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

QByteArray xarPackage(const QByteArray &payload) { return xarFile(xarTocXml(payload.size(), sha1Hex(payload)), payload); }

QByteArray playerPackage(const QList<CpioItem> &items) { return xarPackage(gzipOf(cpioOdc(items))); }

QByteArray apiAnswer(const QString &version, const QString &url, qint64 size, const QByteArray &md5Raw)
{
    const QJsonObject module{{QStringLiteral("id"), QStringLiteral("linux-mono")},
                             {QStringLiteral("name"), QStringLiteral("Linux Build Support (Mono)")},
                             {QStringLiteral("url"), url},
                             {QStringLiteral("type"), QStringLiteral("PKG")},
                             {QStringLiteral("downloadSize"),
                              QJsonObject{{QStringLiteral("value"), double(size)}, {QStringLiteral("unit"), QStringLiteral("BYTE")}}},
                             {QStringLiteral("integrity"), QStringLiteral("md5-") + QString::fromLatin1(md5Raw.toBase64())}};
    const QJsonObject other{{QStringLiteral("id"), QStringLiteral("linux-il2cpp")},
                            {QStringLiteral("url"), QStringLiteral("https://example.invalid/other.pkg")},
                            {QStringLiteral("type"), QStringLiteral("PKG")}};
    QJsonArray downloads;
    for (const char *arch : {"ARM64", "X86_64"})
        downloads.append(QJsonObject{{QStringLiteral("platform"), QStringLiteral("MAC_OS")},
                                     {QStringLiteral("architecture"), QLatin1String(arch)},
                                     {QStringLiteral("modules"), QJsonArray{other, module}}});
    downloads.append(QJsonObject{{QStringLiteral("platform"), QStringLiteral("LINUX")},
                                 {QStringLiteral("architecture"), QStringLiteral("X86_64")},
                                 {QStringLiteral("modules"), QJsonArray{other}}});
    const QJsonObject release{{QStringLiteral("version"), version},
                              {QStringLiteral("shortRevision"), QStringLiteral("0123456789ab")},
                              {QStringLiteral("downloads"), downloads}};
    return QJsonDocument(QJsonObject{{QStringLiteral("offset"), 0},
                                     {QStringLiteral("limit"), 10},
                                     {QStringLiteral("total"), 1},
                                     {QStringLiteral("results"), QJsonArray{release}}})
        .toJson(QJsonDocument::Compact);
}

} // namespace tavern::test
