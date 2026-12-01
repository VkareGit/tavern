// SPDX-License-Identifier: GPL-3.0-or-later
// Written from ECMA-335, 6th edition, partition II, chapters 22, 24 and 25;
// see managedimports.h. Section numbers below are of that partition.

#include "managedimports.h"

#include <QDir>
#include <QFile>
#include <QSet>

#include <algorithm>
#include <array>
#include <optional>

namespace tavern::launch {

namespace {

// A bounds-checked little-endian view. Every read returns nullopt past the
// end, so a lying offset or length can only turn into an error.
class View {
public:
    explicit View(QByteArrayView data) : m_data(data) {}

    qsizetype size() const { return m_data.size(); }

    std::optional<quint32> le(qint64 offset, int width) const
    {
        if (offset < 0 || width <= 0 || offset > m_data.size() - width)
            return std::nullopt;
        quint32 value = 0;
        for (int i = width - 1; i >= 0; --i)
            value = (value << 8) | static_cast<quint8>(m_data.at(static_cast<qsizetype>(offset) + i));
        return value;
    }
    std::optional<quint32> u8(qint64 offset) const { return le(offset, 1); }
    std::optional<quint32> u16(qint64 offset) const { return le(offset, 2); }
    std::optional<quint32> u32(qint64 offset) const { return le(offset, 4); }

    std::optional<QByteArrayView> slice(qint64 offset, qint64 length) const
    {
        if (offset < 0 || length < 0 || offset > m_data.size() || length > m_data.size() - offset)
            return std::nullopt;
        return m_data.sliced(static_cast<qsizetype>(offset), static_cast<qsizetype>(length));
    }

private:
    QByteArrayView m_data;
};

Error malformed(const QString &what)
{
    return makeError(ErrorKind::Malformed, what);
}

struct Section {
    quint32 virtualAddress = 0;
    quint32 virtualSize = 0;
    quint32 rawSize = 0;
    quint32 rawOffset = 0;
};

// 25.3: an RVA lies in the section whose virtual range holds it; only the
// part backed by raw data can be read from the file.
std::optional<qint64> fileOffsetOf(const std::vector<Section> &sections, quint32 rva, quint32 length)
{
    for (const Section &section : sections) {
        const quint32 span = std::max(section.virtualSize, section.rawSize);
        if (rva < section.virtualAddress || rva - section.virtualAddress >= span)
            continue;
        const quint64 inside = rva - section.virtualAddress;
        if (inside + length > section.rawSize)
            return std::nullopt;
        return qint64(section.rawOffset) + qint64(inside);
    }
    return std::nullopt;
}

// Table numbers (22, and the list in 24.2.6).
enum Table : int {
    Module = 0x00, TypeRef = 0x01, TypeDef = 0x02, FieldPtr = 0x03, Field = 0x04, MethodPtr = 0x05,
    MethodDef = 0x06, ParamPtr = 0x07, Param = 0x08, InterfaceImpl = 0x09, MemberRef = 0x0A,
    Constant = 0x0B, CustomAttribute = 0x0C, FieldMarshal = 0x0D, DeclSecurity = 0x0E,
    ClassLayout = 0x0F, FieldLayout = 0x10, StandAloneSig = 0x11, EventMap = 0x12, EventPtr = 0x13,
    Event = 0x14, PropertyMap = 0x15, PropertyPtr = 0x16, Property = 0x17, MethodSemantics = 0x18,
    MethodImpl = 0x19, ModuleRef = 0x1A, TypeSpec = 0x1B, ImplMap = 0x1C, Assembly = 0x20,
    AssemblyRef = 0x23, File = 0x26, ExportedType = 0x27, ManifestResource = 0x28,
    GenericParam = 0x2A, MethodSpec = 0x2B, GenericParamConstraint = 0x2C,
};
constexpr int tableCount = 64;
// A table in a coded index that has no table behind its tag value.
constexpr int unusedTag = -1;

struct Sizes {
    std::array<quint32, tableCount> rows{};
    int string = 2;
    int guid = 2;
    int blob = 2;

    // 24.2.6: a simple index is 2 bytes unless the table has 2^16 rows or more.
    int index(int table) const { return rows[static_cast<std::size_t>(table)] < 0x10000 ? 2 : 4; }

    // 24.2.6: a coded index is 2 bytes if every table it can point to has
    // fewer than 2^(16 - tag bits) rows.
    int coded(int tagBits, std::initializer_list<int> tables) const
    {
        quint32 largest = 0;
        for (int table : tables)
            if (table != unusedTag)
                largest = std::max(largest, rows[static_cast<std::size_t>(table)]);
        return largest < (quint32(1) << (16 - tagBits)) ? 2 : 4;
    }

    int typeDefOrRef() const { return coded(2, {TypeDef, TypeRef, TypeSpec}); }
    int hasConstant() const { return coded(2, {Field, Param, Property}); }
    int hasCustomAttribute() const
    {
        return coded(5, {MethodDef, Field, TypeRef, TypeDef, Param, InterfaceImpl, MemberRef, Module,
                         DeclSecurity, Property, Event, StandAloneSig, ModuleRef, TypeSpec, Assembly,
                         AssemblyRef, File, ExportedType, ManifestResource, GenericParam,
                         GenericParamConstraint, MethodSpec});
    }
    int hasFieldMarshal() const { return coded(1, {Field, Param}); }
    int hasDeclSecurity() const { return coded(2, {TypeDef, MethodDef, Assembly}); }
    int memberRefParent() const { return coded(3, {TypeDef, TypeRef, ModuleRef, MethodDef, TypeSpec}); }
    int hasSemantics() const { return coded(1, {Event, Property}); }
    int methodDefOrRef() const { return coded(1, {MethodDef, MemberRef}); }
    int memberForwarded() const { return coded(1, {Field, MethodDef}); }
    int customAttributeType() const { return coded(3, {unusedTag, unusedTag, MethodDef, MemberRef, unusedTag}); }
    int resolutionScope() const { return coded(2, {Module, ModuleRef, AssemblyRef, TypeRef}); }

    // The row size of every table up to ImplMap, column by column as in 22.
    int rowSize(int table) const
    {
        const int s = string, g = guid, b = blob;
        switch (table) {
        case Module: return 2 + s + g + g + g;
        case TypeRef: return resolutionScope() + s + s;
        case TypeDef: return 4 + s + s + typeDefOrRef() + index(Field) + index(MethodDef);
        case FieldPtr: return index(Field);
        case Field: return 2 + s + b;
        case MethodPtr: return index(MethodDef);
        case MethodDef: return 4 + 2 + 2 + s + b + index(Param);
        case ParamPtr: return index(Param);
        case Param: return 2 + 2 + s;
        case InterfaceImpl: return index(TypeDef) + typeDefOrRef();
        case MemberRef: return memberRefParent() + s + b;
        case Constant: return 2 + hasConstant() + b;
        case CustomAttribute: return hasCustomAttribute() + customAttributeType() + b;
        case FieldMarshal: return hasFieldMarshal() + b;
        case DeclSecurity: return 2 + hasDeclSecurity() + b;
        case ClassLayout: return 2 + 4 + index(TypeDef);
        case FieldLayout: return 4 + index(Field);
        case StandAloneSig: return b;
        case EventMap: return index(TypeDef) + index(Event);
        case EventPtr: return index(Event);
        case Event: return 2 + s + typeDefOrRef();
        case PropertyMap: return index(TypeDef) + index(Property);
        case PropertyPtr: return index(Property);
        case Property: return 2 + s + b;
        case MethodSemantics: return 2 + index(MethodDef) + hasSemantics();
        case MethodImpl: return index(TypeDef) + methodDefOrRef() + methodDefOrRef();
        case ModuleRef: return s;
        case TypeSpec: return b;
        case ImplMap: return 2 + memberForwarded() + s + index(ModuleRef);
        default: return 0;
        }
    }
};

class Metadata {
public:
    Metadata(View tables, View strings, View blobs, Sizes sizes, std::array<qint64, tableCount> starts)
        : m_tables(tables), m_strings(strings), m_blobs(blobs), m_sizes(sizes), m_starts(starts)
    {
    }

    const Sizes &sizes() const { return m_sizes; }

    // Column `offset` (bytes into the row) of row `row` (1-based) of `table`.
    std::optional<quint32> column(int table, quint32 row, int offset, int width) const
    {
        if (row == 0 || row > m_sizes.rows[static_cast<std::size_t>(table)])
            return std::nullopt;
        const qint64 start = m_starts[static_cast<std::size_t>(table)] +
                             qint64(row - 1) * m_sizes.rowSize(table) + offset;
        return m_tables.le(start, width);
    }

    // 24.2.3: a NUL-terminated UTF-8 string starting at `index` in #Strings.
    std::optional<QString> string(quint32 index) const
    {
        if (index >= quint32(m_strings.size()))
            return std::nullopt;
        const auto rest = m_strings.slice(index, m_strings.size() - index);
        if (!rest)
            return std::nullopt;
        const qsizetype end = rest->indexOf('\0');
        if (end < 0)
            return std::nullopt;
        const QByteArrayView bytes = rest->first(end);
        if (!bytes.isValidUtf8())
            return std::nullopt;
        return QString::fromUtf8(bytes);
    }

    // 24.2.4: the blob at `index` in #Blob, after its compressed length.
    std::optional<QByteArrayView> blob(quint32 index) const
    {
        const auto first = m_blobs.u8(index);
        if (!first)
            return std::nullopt;
        qint64 length = 0, header = 0;
        if ((*first & 0x80) == 0) {
            length = *first;
            header = 1;
        } else if ((*first & 0xC0) == 0x80) {
            const auto second = m_blobs.u8(qint64(index) + 1);
            if (!second)
                return std::nullopt;
            length = ((*first & 0x3F) << 8) | *second;
            header = 2;
        } else if ((*first & 0xE0) == 0xC0) {
            const auto b1 = m_blobs.u8(qint64(index) + 1), b2 = m_blobs.u8(qint64(index) + 2), b3 = m_blobs.u8(qint64(index) + 3);
            if (!b1 || !b2 || !b3)
                return std::nullopt;
            length = (qint64(*first & 0x1F) << 24) | (*b1 << 16) | (*b2 << 8) | *b3;
            header = 4;
        } else {
            return std::nullopt;
        }
        return m_blobs.slice(qint64(index) + header, length);
    }

private:
    View m_tables;
    View m_strings;
    View m_blobs;
    Sizes m_sizes;
    std::array<qint64, tableCount> m_starts;
};

Result<Metadata> openMetadata(const View &file)
{
    // 25.2.1: the DOS header's e_lfanew at 0x3C points at "PE\0\0".
    if (file.u16(0) != 0x5A4D)
        return malformed(QStringLiteral("no MZ header"));
    const auto peOffset = file.u32(0x3C);
    if (!peOffset || file.u32(*peOffset) != 0x00004550)
        return malformed(QStringLiteral("no PE signature"));
    const qint64 coff = qint64(*peOffset) + 4;
    const auto sectionCount = file.u16(coff + 2);
    const auto optionalSize = file.u16(coff + 16);
    if (!sectionCount || !optionalSize)
        return malformed(QStringLiteral("truncated COFF header"));
    const qint64 optional = coff + 20;
    // 25.2.3: PE32 (0x10b) has the data directories at 96, PE32+ (0x20b) at 112.
    const auto magic = file.u16(optional);
    qint64 directories = 0;
    qint64 countOffset = 0;
    if (magic == 0x10b) {
        directories = optional + 96;
        countOffset = optional + 92;
    } else if (magic == 0x20b) {
        directories = optional + 112;
        countOffset = optional + 108;
    } else {
        return malformed(QStringLiteral("unknown optional header magic"));
    }
    const auto directoryCount = file.u32(countOffset);
    if (!directoryCount)
        return malformed(QStringLiteral("truncated optional header"));
    // Data directory 14 is the CLI header; a native DLL has none.
    if (*directoryCount < 15 || qint64(14) * 8 + 8 > qint64(*optionalSize) - (directories - optional))
        return makeError(ErrorKind::Unsupported, QStringLiteral("not a .NET assembly (no CLI header directory)"));
    const auto cliRva = file.u32(directories + 14 * 8);
    const auto cliSize = file.u32(directories + 14 * 8 + 4);
    if (!cliRva || !cliSize)
        return malformed(QStringLiteral("truncated data directories"));
    if (*cliRva == 0)
        return makeError(ErrorKind::Unsupported, QStringLiteral("not a .NET assembly (empty CLI header directory)"));

    std::vector<Section> sections;
    const qint64 table = optional + *optionalSize;
    for (quint32 i = 0; i < *sectionCount; ++i) {
        const qint64 at = table + qint64(i) * 40;
        const auto vsize = file.u32(at + 8), va = file.u32(at + 12), rsize = file.u32(at + 16), roff = file.u32(at + 20);
        if (!vsize || !va || !rsize || !roff)
            return malformed(QStringLiteral("truncated section table"));
        sections.push_back(Section{*va, *vsize, *rsize, *roff});
    }

    // 25.3.3: the CLI header; MetaData RVA and size at 8 and 12.
    const auto cli = fileOffsetOf(sections, *cliRva, 16);
    if (!cli)
        return malformed(QStringLiteral("the CLI header lies outside the file"));
    const auto metaRva = file.u32(*cli + 8);
    const auto metaSize = file.u32(*cli + 12);
    if (!metaRva || !metaSize)
        return malformed(QStringLiteral("truncated CLI header"));
    const auto metaOffset = fileOffsetOf(sections, *metaRva, *metaSize);
    if (!metaOffset)
        return malformed(QStringLiteral("the metadata lies outside the file"));
    const auto metaBytes = file.slice(*metaOffset, *metaSize);
    if (!metaBytes)
        return malformed(QStringLiteral("the metadata lies outside the file"));
    const View meta(*metaBytes);

    // 24.2.1: metadata root.
    if (meta.u32(0) != 0x424A5342)
        return malformed(QStringLiteral("no BSJB metadata signature"));
    const auto versionLength = meta.u32(12);
    if (!versionLength || *versionLength > 255 || *versionLength % 4 != 0)
        return malformed(QStringLiteral("bad metadata version length"));
    const qint64 afterVersion = 16 + qint64(*versionLength);
    const auto streamCount = meta.u16(afterVersion + 2);
    if (!streamCount)
        return malformed(QStringLiteral("truncated metadata root"));

    // 24.2.2: stream headers: offset, size, NUL-terminated name padded to 4.
    std::optional<QByteArrayView> tilde, strings;
    // #Blob holds the method signatures; an assembly without one has none
    // to read, and every return shape is then Unknown.
    QByteArrayView blobs;
    qint64 at = afterVersion + 4;
    for (quint32 i = 0; i < *streamCount; ++i) {
        const auto offset = meta.u32(at), size = meta.u32(at + 4);
        const auto rest = meta.slice(at + 8, std::min<qint64>(32, meta.size() - (at + 8)));
        if (!offset || !size || !rest)
            return malformed(QStringLiteral("truncated stream header"));
        const qsizetype nameEnd = rest->indexOf('\0');
        if (nameEnd < 0)
            return malformed(QStringLiteral("unterminated stream name"));
        const QByteArrayView name = rest->first(nameEnd);
        const auto body = meta.slice(*offset, *size);
        if (!body)
            return malformed(QStringLiteral("stream %1 lies outside the metadata").arg(QString::fromLatin1(name)));
        if (name == "#~")
            tilde = body;
        else if (name == "#Strings")
            strings = body;
        else if (name == "#Blob")
            blobs = *body;
        else if (name == "#-")
            return makeError(ErrorKind::Unsupported, QStringLiteral("uncompressed #- table stream"));
        at += 8 + ((nameEnd + 1 + 3) / 4) * 4;
    }
    if (!tilde || !strings)
        return malformed(QStringLiteral("no #~ or #Strings stream"));

    // 24.2.6: the #~ header.
    const View tables(*tilde);
    const auto heapSizes = tables.u8(6);
    const auto validLow = tables.u32(8), validHigh = tables.u32(12);
    if (!heapSizes || !validLow || !validHigh)
        return malformed(QStringLiteral("truncated #~ header"));
    if (*heapSizes & 0x40)
        return makeError(ErrorKind::Unsupported, QStringLiteral("#~ header with extra data"));
    Sizes sizes;
    sizes.string = (*heapSizes & 0x01) ? 4 : 2;
    sizes.guid = (*heapSizes & 0x02) ? 4 : 2;
    sizes.blob = (*heapSizes & 0x04) ? 4 : 2;
    const quint64 valid = (quint64(*validHigh) << 32) | *validLow;
    qint64 cursor = 24;
    for (int t = 0; t < tableCount; ++t) {
        if (!(valid & (quint64(1) << t)))
            continue;
        const auto rows = tables.u32(cursor);
        if (!rows)
            return malformed(QStringLiteral("truncated row counts"));
        sizes.rows[static_cast<std::size_t>(t)] = *rows;
        cursor += 4;
    }
    // Tables follow in table-number order; only those up to ImplMap matter.
    std::array<qint64, tableCount> starts{};
    for (int t = 0; t <= ImplMap; ++t) {
        starts[static_cast<std::size_t>(t)] = cursor;
        const qint64 bytes = qint64(sizes.rows[static_cast<std::size_t>(t)]) * sizes.rowSize(t);
        if (bytes > tables.size() - cursor)
            return malformed(QStringLiteral("table 0x%1 runs past the #~ stream").arg(t, 2, 16, QLatin1Char('0')));
        cursor += bytes;
    }
    return Metadata(tables, View(*strings), View(blobs), sizes, starts);
}

// 23.2: a compressed unsigned integer at `at`, which moves past it.
std::optional<quint32> compressed(QByteArrayView bytes, qsizetype &at)
{
    if (at >= bytes.size())
        return std::nullopt;
    const auto first = static_cast<quint8>(bytes.at(at));
    int length = (first & 0x80) == 0 ? 1 : (first & 0xC0) == 0x80 ? 2 : (first & 0xE0) == 0xC0 ? 4 : 0;
    if (length == 0 || at + length > bytes.size())
        return std::nullopt;
    quint32 value = length == 1 ? first : length == 2 ? (first & 0x3F) : (first & 0x1F);
    for (int i = 1; i < length; ++i)
        value = (value << 8) | static_cast<quint8>(bytes.at(at + i));
    at += length;
    return value;
}

// A type's name and namespace, from a TypeDef or TypeRef row.
struct TypeName {
    QString name;
    QString space;
};

std::optional<TypeName> typeDefName(const Metadata &metadata, quint32 row)
{
    const Sizes &sizes = metadata.sizes();
    const auto name = metadata.column(TypeDef, row, 4, sizes.string);
    const auto space = metadata.column(TypeDef, row, 4 + sizes.string, sizes.string);
    if (!name || !space)
        return std::nullopt;
    const auto nameText = metadata.string(*name), spaceText = metadata.string(*space);
    if (!nameText || !spaceText)
        return std::nullopt;
    return TypeName{*nameText, *spaceText};
}

std::optional<TypeName> typeRefName(const Metadata &metadata, quint32 row)
{
    const Sizes &sizes = metadata.sizes();
    const int scope = sizes.resolutionScope();
    const auto name = metadata.column(TypeRef, row, scope, sizes.string);
    const auto space = metadata.column(TypeRef, row, scope + sizes.string, sizes.string);
    if (!name || !space)
        return std::nullopt;
    const auto nameText = metadata.string(*name), spaceText = metadata.string(*space);
    if (!nameText || !spaceText)
        return std::nullopt;
    return TypeName{*nameText, *spaceText};
}

// A TypeDefOrRef coded index (24.2.6, two tag bits) or a
// TypeDefOrRefOrSpecEncoded (23.2.8): the same tags, 0 TypeDef, 1 TypeRef.
std::optional<TypeName> typeDefOrRefName(const Metadata &metadata, quint32 coded)
{
    const quint32 row = coded >> 2;
    switch (coded & 3) {
    case 0: return typeDefName(metadata, row);
    case 1: return typeRefName(metadata, row);
    default: return std::nullopt;
    }
}

// The primitive value types by name (II.23.1.16 gives them their own
// element types, which compilers use, but a signature may still name one).
std::optional<ReturnShape> primitiveByName(const TypeName &type)
{
    if (type.space != QLatin1String("System"))
        return std::nullopt;
    static const QStringList integers{QStringLiteral("Boolean"), QStringLiteral("Char"),    QStringLiteral("SByte"),
                                      QStringLiteral("Byte"),    QStringLiteral("Int16"),   QStringLiteral("UInt16"),
                                      QStringLiteral("Int32"),   QStringLiteral("UInt32"),  QStringLiteral("Int64"),
                                      QStringLiteral("UInt64"),  QStringLiteral("IntPtr"),  QStringLiteral("UIntPtr")};
    if (integers.contains(type.name))
        return ReturnShape::Integer;
    if (type.name == QLatin1String("Single") || type.name == QLatin1String("Double"))
        return ReturnShape::Float;
    return std::nullopt;
}

// Whether TypeDef `row` is an enum: it extends System.Enum (22.37, II.14.3).
bool isEnumDef(const Metadata &metadata, quint32 row)
{
    const Sizes &sizes = metadata.sizes();
    const auto extends = metadata.column(TypeDef, row, 4 + 2 * sizes.string, sizes.typeDefOrRef());
    if (!extends)
        return false;
    const auto base = typeDefOrRefName(metadata, *extends);
    return base && base->space == QLatin1String("System") && base->name == QLatin1String("Enum");
}

QString fullName(const TypeName &type)
{
    return type.space.isEmpty() ? type.name : type.space + u'.' + type.name;
}

// The return shape of MethodDef `row` from its signature (23.2.1, 23.2.11);
// `valueType` receives the name of a value type another assembly defines.
ReturnShape returnShapeOf(const Metadata &metadata, quint32 row, QString &valueType)
{
    const Sizes &sizes = metadata.sizes();
    const auto index = metadata.column(MethodDef, row, 8 + sizes.string, sizes.blob);
    if (!index || *index == 0)
        return ReturnShape::Unknown;
    const auto signature = metadata.blob(*index);
    if (!signature || signature->isEmpty())
        return ReturnShape::Unknown;
    const QByteArrayView bytes = *signature;
    qsizetype at = 0;
    const auto convention = static_cast<quint8>(bytes.at(at++));
    if (convention & 0x10)  // GENERIC: GenParamCount
        if (!compressed(bytes, at))
            return ReturnShape::Unknown;
    if (!compressed(bytes, at))  // ParamCount
        return ReturnShape::Unknown;
    for (;;) {
        if (at >= bytes.size())
            return ReturnShape::Unknown;
        const auto element = static_cast<quint8>(bytes.at(at++));
        switch (element) {
        case 0x1F:  // CMOD_REQD
        case 0x20:  // CMOD_OPT
            if (!compressed(bytes, at))
                return ReturnShape::Unknown;
            continue;
        case 0x01:
            return ReturnShape::Void;
        case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07:
        case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x18: case 0x19:
            return ReturnShape::Integer;
        case 0x0C: case 0x0D:
            return ReturnShape::Float;
        case 0x0E: case 0x0F: case 0x10: case 0x12: case 0x14: case 0x1B: case 0x1C: case 0x1D:
            return ReturnShape::Pointer;
        case 0x15:  // GENERICINST (CLASS | VALUETYPE) TypeDefOrRefOrSpecEncoded ...
            if (at >= bytes.size())
                return ReturnShape::Unknown;
            return static_cast<quint8>(bytes.at(at)) == 0x12 ? ReturnShape::Pointer : ReturnShape::Struct;
        case 0x16:  // TYPEDBYREF
            return ReturnShape::Struct;
        case 0x11: {  // VALUETYPE TypeDefOrRefOrSpecEncoded
            const auto coded = compressed(bytes, at);
            if (!coded)
                return ReturnShape::Unknown;
            const auto type = typeDefOrRefName(metadata, *coded);
            if (!type)
                return ReturnShape::Unknown;
            if (const auto primitive = primitiveByName(*type))
                return *primitive;
            if ((*coded & 3) == 0)
                return isEnumDef(metadata, *coded >> 2) ? ReturnShape::Integer : ReturnShape::Struct;
            valueType = fullName(*type);
            return ReturnShape::Struct;
        }
        default:  // VAR, MVAR and anything else
            return ReturnShape::Unknown;
        }
    }
}

struct ImageImports {
    std::vector<NativeImport> imports;
    // "Namespace.Name" of every enum this assembly defines.
    QSet<QString> enums;
};

Result<ImageImports> readImage(QByteArrayView image)
{
    auto opened = openMetadata(View(image));
    if (!opened)
        return opened.error();
    const Metadata &metadata = *opened;
    const Sizes &sizes = metadata.sizes();

    const int forwardedWidth = sizes.memberForwarded();
    const int nameOffset = 2 + forwardedWidth;
    const int scopeOffset = nameOffset + sizes.string;
    // MethodDef: RVA(4) ImplFlags(2) Flags(2) Name.
    const int methodNameOffset = 8;

    std::vector<NativeImport> imports;
    const quint32 rows = sizes.rows[ImplMap];
    imports.reserve(rows);
    for (quint32 row = 1; row <= rows; ++row) {
        const auto forwarded = metadata.column(ImplMap, row, 2, forwardedWidth);
        const auto nameIndex = metadata.column(ImplMap, row, nameOffset, sizes.string);
        const auto scope = metadata.column(ImplMap, row, scopeOffset, sizes.index(ModuleRef));
        if (!forwarded || !nameIndex || !scope)
            return malformed(QStringLiteral("ImplMap row %1 is truncated").arg(row));
        const auto moduleIndex = metadata.column(ModuleRef, *scope, 0, sizes.string);
        if (!moduleIndex)
            return malformed(QStringLiteral("ImplMap row %1 names ModuleRef %2, which does not exist").arg(row).arg(*scope));
        const auto module = metadata.string(*moduleIndex);
        const auto entry = metadata.string(*nameIndex);
        if (!module || !entry)
            return malformed(QStringLiteral("ImplMap row %1 has a bad string index").arg(row));

        // MemberForwarded: tag bit 0 = Field (0) or MethodDef (1).
        QString method, valueType;
        ReturnShape returns = ReturnShape::Unknown;
        if ((*forwarded & 1) == 1) {
            const quint32 methodRow = *forwarded >> 1;
            const auto methodName = metadata.column(MethodDef, methodRow, methodNameOffset, sizes.string);
            const auto name = methodName ? metadata.string(*methodName) : std::nullopt;
            if (!name)
                return malformed(QStringLiteral("ImplMap row %1 names a MethodDef that does not exist").arg(row));
            method = *name;
            returns = returnShapeOf(metadata, methodRow, valueType);
        }
        // An empty import name means the entry point is the method's name.
        const QString entryPoint = entry->isEmpty() ? method : *entry;
        // ECMA-335 II.22.22 and II.22.31: both names are non-empty strings.
        // Without them the row names nothing Mono could look up, and the
        // stand-in check would ask the stand-ins for a function called ""
        // (found by fuzz_managedimports).
        if (module->isEmpty() || entryPoint.isEmpty())
            return malformed(QStringLiteral("ImplMap row %1 has no %2").arg(row).arg(module->isEmpty() ? QStringLiteral("module name")
                                                                                                         : QStringLiteral("entry point")));
        imports.push_back(NativeImport{*module, entryPoint, method, returns, valueType});
    }
    ImageImports result{std::move(imports), {}};
    // Enums only matter when another assembly's import returns one.
    for (quint32 row = 1; row <= sizes.rows[TypeDef]; ++row)
        if (isEnumDef(metadata, row))
            if (const auto type = typeDefName(metadata, row))
                result.enums.insert(fullName(*type));
    return result;
}

} // namespace

QString nameOf(ReturnShape shape)
{
    switch (shape) {
    case ReturnShape::Void: return QStringLiteral("void");
    case ReturnShape::Integer: return QStringLiteral("integer");
    case ReturnShape::Float: return QStringLiteral("float");
    case ReturnShape::Pointer: return QStringLiteral("pointer");
    case ReturnShape::Struct: return QStringLiteral("struct");
    case ReturnShape::Unknown: break;
    }
    return QStringLiteral("unknown");
}

Result<std::vector<NativeImport>> readNativeImports(QByteArrayView image)
{
    auto read = readImage(image);
    if (!read)
        return read.error();
    return std::move(read->imports);
}

Result<std::vector<AssemblyImports>> readManagedDirectory(const QString &managedDir)
{
    const QDir dir(managedDir);
    if (!dir.exists())
        return makeError(ErrorKind::NotFound, QStringLiteral("%1 does not exist").arg(managedDir));
    // Case-sensitive "*.dll", the spelling every file of the game uses.
    const QStringList names = dir.entryList({QStringLiteral("*.dll")}, QDir::Files, QDir::Name);
    if (names.isEmpty())
        return makeError(ErrorKind::NotFound, QStringLiteral("%1 holds no DLL").arg(managedDir));
    std::vector<AssemblyImports> result;
    result.reserve(static_cast<std::size_t>(names.size()));
    QSet<QString> enums;
    for (const QString &name : names) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::ReadOnly))
            return makeError(ErrorKind::Io, QStringLiteral("%1: %2").arg(file.fileName(), file.errorString()));
        // Mapped, not read: only the headers and the tables are touched.
        const qint64 size = file.size();
        uchar *mapped = size > 0 ? file.map(0, size) : nullptr;
        if (!mapped)
            return makeError(ErrorKind::Io, QStringLiteral("%1: cannot map the file").arg(file.fileName()));
        auto read = readImage(QByteArrayView(reinterpret_cast<const char *>(mapped), size));
        file.unmap(mapped);
        if (!read)
            return read.error().within(name);
        enums.unite(read->enums);
        result.push_back(AssemblyImports{name, std::move(read->imports)});
    }
    for (AssemblyImports &assembly : result)
        for (NativeImport &import : assembly.imports)
            if (!import.valueType.isEmpty() && enums.contains(import.valueType))
                import.returns = ReturnShape::Integer;
    return result;
}

} // namespace tavern::launch
