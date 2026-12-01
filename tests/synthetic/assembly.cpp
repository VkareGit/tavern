// SPDX-License-Identifier: GPL-3.0-or-later
// The other files of a fake game the installer's and launcher's tests need:
// an icns icon, a managed assembly with P/Invoke imports, and the stand-ins
// built next to the program under test.
#include "syntheticbuild.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <utility>

namespace tavern::test {

namespace {

void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int shift = 8 * (width - 1); shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

} // namespace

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
    // #Blob (24.2.4): index 0 is the empty blob; one MethodDefSig (23.2.1)
    // per method: DEFAULT, no parameters, the return type. TypeDef 2 is the
    // enum, 3 the struct (TypeDefOrRefOrSpecEncoded, 23.2.8: row << 2).
    QByteArray blobs(1, '\0');
    QList<quint32> signatures;
    for (const SyntheticImport &import : imports) {
        QByteArray signature("\0\0", 2);
        signature += char(import.returns);
        if (import.returns == 0x11)
            signature += char((import.returnsStruct ? 3 : 2) << 2);
        signatures.append(quint32(blobs.size()));
        blobs += char(signature.size());
        blobs += signature;
    }

    // #~ (24.2.6): every index is 2 bytes (HeapSizes 0, small tables).
    const quint64 valid = (quint64(1) << 0x00) | (quint64(1) << 0x01) | (quint64(1) << 0x02) | (imports.isEmpty() ? 0 : (quint64(1) << 0x06))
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
    appendLe(tables, 2, 4);    // TypeRef rows
    appendLe(tables, 3, 4);    // TypeDef rows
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
    // TypeRef (22.38): ResolutionScope, TypeName, TypeNamespace.
    for (const char *name : {"Enum", "ValueType"}) {
        appendLe(tables, 0, 2);
        appendLe(tables, string(name), 2);
        appendLe(tables, string("System"), 2);
    }
    // TypeDef (22.37): Flags, TypeName, TypeNamespace, Extends (a
    // TypeDefOrRef coded index, TypeRef tag 1), FieldList, MethodList.
    appendLe(tables, 0x00100081, 4);
    appendLe(tables, string("NativeMethods"), 2);
    appendLe(tables, string("Synthetic"), 2);
    appendLe(tables, 0, 2);
    appendLe(tables, 1, 2);
    appendLe(tables, 1, 2);
    for (const auto &[name, base] : {std::pair{"ReturnedEnum", 1}, std::pair{"ReturnedStruct", 2}}) {
        appendLe(tables, 0x00000101, 4);  // Public | Sealed
        appendLe(tables, string(name), 2);
        appendLe(tables, string("Synthetic"), 2);
        appendLe(tables, quint64(base << 2 | 1), 2);
        appendLe(tables, 1, 2);
        appendLe(tables, quint64(imports.size() + 1), 2);
    }
    // MethodDef (22.26): RVA, ImplFlags, Flags, Name, Signature, ParamList.
    for (qsizetype i = 0; i < imports.size(); ++i) {
        appendLe(tables, 0, 4);
        appendLe(tables, 0x0080, 2);  // PreserveSig
        appendLe(tables, 0x2096, 2);  // Static | HideBySig | PinvokeImpl | Assembly
        appendLe(tables, string("Call" + QByteArray::number(i)), 2);
        appendLe(tables, signatures.at(i), 2);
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
    padTo(blobs, 4);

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
    appendLe(root, 3, 2);  // Streams
    const QByteArray tildeName("#~\0\0", 4), stringsName("#Strings\0\0\0\0", 12), blobName("#Blob\0\0\0", 8);
    const qsizetype headers = root.size() + 8 + tildeName.size() + 8 + stringsName.size() + 8 + blobName.size();
    appendLe(root, quint64(headers), 4);
    appendLe(root, quint64(tables.size()), 4);
    root += tildeName;
    appendLe(root, quint64(headers + tables.size()), 4);
    appendLe(root, quint64(strings.size()), 4);
    root += stringsName;
    appendLe(root, quint64(headers + tables.size() + strings.size()), 4);
    appendLe(root, quint64(blobs.size()), 4);
    root += blobName;
    const QByteArray metadata = root + tables + strings + blobs;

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
