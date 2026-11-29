// SPDX-License-Identifier: GPL-3.0-or-later
// Written from the System V ABI ELF chapter and elf(5); see elfexports.h.

#include "elfexports.h"

#include <QFile>

#include <optional>

namespace tavern::launch {

namespace {

std::optional<quint64> le(QByteArrayView data, quint64 offset, int width)
{
    if (offset > quint64(data.size()) || quint64(width) > quint64(data.size()) - offset)
        return std::nullopt;
    quint64 value = 0;
    for (int i = width - 1; i >= 0; --i)
        value = (value << 8) | static_cast<quint8>(data.at(static_cast<qsizetype>(offset) + i));
    return value;
}

Error malformed(const QString &what)
{
    return makeError(ErrorKind::Malformed, what);
}

constexpr quint32 shtDynsym = 11;
constexpr quint32 shtStrtab = 3;
constexpr quint64 symbolSize = 24;   // sizeof(Elf64_Sym)
constexpr quint64 sectionSize = 64;  // sizeof(Elf64_Shdr)

} // namespace

Result<QSet<QString>> readElfExports(QByteArrayView image)
{
    if (image.size() < 64 || !image.startsWith("\x7f" "ELF"))
        return malformed(QStringLiteral("not an ELF file"));
    // e_ident[EI_CLASS] = ELFCLASS64, e_ident[EI_DATA] = ELFDATA2LSB.
    if (image.at(4) != 2 || image.at(5) != 1)
        return makeError(ErrorKind::Unsupported, QStringLiteral("not a 64-bit little-endian ELF file"));
    const auto shoff = le(image, 0x28, 8);
    const auto shentsize = le(image, 0x3A, 2);
    const auto shnum = le(image, 0x3C, 2);
    if (!shoff || !shentsize || !shnum || *shentsize != sectionSize)
        return malformed(QStringLiteral("bad section header table"));
    // The whole table inside the file before any index into it (review N3):
    // then no offset computed below can wrap around.
    const quint64 fileSize = quint64(image.size());
    if (*shoff > fileSize || *shnum > (fileSize - *shoff) / sectionSize)
        return malformed(QStringLiteral("the section header table is outside the file"));

    struct Header {
        quint32 type = 0;
        quint64 offset = 0;
        quint64 size = 0;
        quint32 link = 0;
        quint64 entsize = 0;
    };
    auto header = [&](quint64 index) -> std::optional<Header> {
        const quint64 at = *shoff + index * sectionSize;
        const auto type = le(image, at + 4, 4), offset = le(image, at + 24, 8), size = le(image, at + 32, 8),
                   link = le(image, at + 40, 4), entsize = le(image, at + 56, 8);
        if (!type || !offset || !size || !link || !entsize)
            return std::nullopt;
        return Header{quint32(*type), *offset, *size, quint32(*link), *entsize};
    };

    for (quint64 i = 0; i < *shnum; ++i) {
        const auto symbols = header(i);
        if (!symbols)
            return malformed(QStringLiteral("truncated section header %1").arg(i));
        if (symbols->type != shtDynsym)
            continue;
        if (symbols->entsize != symbolSize || symbols->link >= *shnum || symbols->offset > fileSize
            || symbols->size > fileSize - symbols->offset)
            return malformed(QStringLiteral("bad .dynsym section"));
        const auto strings = header(symbols->link);
        if (!strings || strings->type != shtStrtab || strings->offset > quint64(image.size()) ||
            strings->size > quint64(image.size()) - strings->offset)
            return malformed(QStringLiteral("bad dynamic string table"));
        const QByteArrayView names = image.sliced(static_cast<qsizetype>(strings->offset),
                                                  static_cast<qsizetype>(strings->size));
        QSet<QString> exports;
        const quint64 count = symbols->size / symbolSize;
        for (quint64 s = 1; s < count; ++s) {  // entry 0 is the undefined symbol
            const quint64 at = symbols->offset + s * symbolSize;
            const auto name = le(image, at, 4), info = le(image, at + 4, 1), other = le(image, at + 5, 1),
                       shndx = le(image, at + 6, 2);
            if (!name || !info || !other || !shndx)
                return malformed(QStringLiteral("truncated .dynsym"));
            const quint64 binding = *info >> 4;
            const quint64 visibility = *other & 3;
            // Defined (not SHN_UNDEF), STB_GLOBAL or STB_WEAK, STV_DEFAULT or STV_PROTECTED.
            if (*shndx == 0 || (binding != 1 && binding != 2) || (visibility != 0 && visibility != 3))
                continue;
            if (*name >= quint64(names.size()))
                return malformed(QStringLiteral("symbol name outside the string table"));
            const QByteArrayView rest = names.sliced(static_cast<qsizetype>(*name));
            const qsizetype end = rest.indexOf('\0');
            if (end < 0)
                return malformed(QStringLiteral("unterminated symbol name"));
            // A symbol without a name is nothing dlsym could find (found by
            // fuzz_elfexports). The test is on the text: fromUtf8 drops a
            // leading byte order mark, so "\xef\xbb\xbf" comes out empty too.
            const QString text = QString::fromUtf8(rest.first(end));
            if (!text.isEmpty())
                exports.insert(text);
        }
        return exports;
    }
    return malformed(QStringLiteral("no dynamic symbol table"));
}

Result<QSet<QString>> readElfExportsOfFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeError(ErrorKind::Io, QStringLiteral("%1: %2").arg(path, file.errorString()));
    const qint64 size = file.size();
    uchar *mapped = size > 0 ? file.map(0, size) : nullptr;
    if (!mapped)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1: empty or unmappable").arg(path));
    auto exports = readElfExports(QByteArrayView(reinterpret_cast<const char *>(mapped), size));
    file.unmap(mapped);
    if (!exports)
        return exports.error().within(path);
    return exports;
}

} // namespace tavern::launch
