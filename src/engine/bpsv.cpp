// SPDX-License-Identifier: GPL-3.0-or-later
#include "bpsv.h"

#include <limits>

#include "textfields.h"

namespace tavern {

namespace {

Error malformed(qsizetype lineNumber, const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("BPSV line %1: %2").arg(lineNumber).arg(message));
}

// The widest field any recorded table has is HEX:16; the limits leave room
// for other products without letting a header ask for absurd cells.
constexpr quint64 maxHexWidth = 64;
constexpr quint64 maxDecWidth = 8;
constexpr quint64 maxStringWidth = 1u << 20;

Result<BpsvColumn> parseColumn(QStringView spec, qsizetype lineNumber)
{
    const qsizetype bang = spec.indexOf(u'!');
    const qsizetype colon = spec.lastIndexOf(u':');
    if (bang <= 0 || colon < bang)
        return malformed(lineNumber, QStringLiteral("column '%1' is not Name!TYPE:width").arg(spec));
    BpsvColumn column;
    column.name = spec.first(bang).toString();
    const QStringView type = spec.sliced(bang + 1, colon - bang - 1);
    quint64 maxWidth = 0;
    // The type is read without regard to case (as the BPSV description
    // allows); the recorded
    // `versions` header indeed spells one column `String:0`.
    if (type.compare(u"STRING", Qt::CaseInsensitive) == 0) {
        column.type = BpsvType::String;
        maxWidth = maxStringWidth;
    } else if (type.compare(u"HEX", Qt::CaseInsensitive) == 0) {
        column.type = BpsvType::Hex;
        maxWidth = maxHexWidth;
    } else if (type.compare(u"DEC", Qt::CaseInsensitive) == 0) {
        column.type = BpsvType::Dec;
        maxWidth = maxDecWidth;
    } else {
        return malformed(lineNumber, QStringLiteral("column '%1' has the unknown type '%2'")
                                         .arg(column.name, type));
    }
    const auto width = parseDecimal(spec.sliced(colon + 1), maxWidth);
    if (!width || (column.type != BpsvType::String && *width == 0))
        return malformed(lineNumber, QStringLiteral("column '%1' has an invalid width").arg(column.name));
    column.width = static_cast<int>(*width);
    return column;
}

bool isHexCell(QStringView cell, int width)
{
    if (cell.size() != 2 * qsizetype(width))
        return false;
    for (const QChar c : cell) {
        const char16_t u = c.unicode();
        const bool digit = (u >= u'0' && u <= u'9') || (u >= u'a' && u <= u'f') || (u >= u'A' && u <= u'F');
        if (!digit)
            return false;
    }
    return true;
}

bool isDecCell(QStringView cell, int width)
{
    const quint64 max = width >= 8 ? std::numeric_limits<quint64>::max() : (quint64(1) << (8 * width)) - 1;
    return parseDecimal(cell, max).has_value();
}

// Reads `## seqn = N`. Returns nullopt for any other comment, an Error for a
// seqn line that is there but broken.
std::optional<Result<quint64>> readSeqn(QStringView line, qsizetype lineNumber)
{
    if (!line.startsWith(u"##"))
        return std::nullopt;
    QStringView rest = line.sliced(2).trimmed();
    if (!rest.startsWith(u"seqn"))
        return std::nullopt;
    rest = rest.sliced(4).trimmed();
    if (!rest.startsWith(u'='))
        return std::nullopt;
    const auto value = parseDecimal(rest.sliced(1).trimmed());
    if (!value)
        return Result<quint64>(malformed(lineNumber, QStringLiteral("the seqn line has no valid number")));
    return Result<quint64>(*value);
}

} // namespace

std::optional<qsizetype> BpsvTable::columnIndex(QAnyStringView name) const
{
    for (qsizetype i = 0; i < columns.size(); ++i) {
        if (QAnyStringView::compare(columns.at(i).name, name) == 0)
            return i;
    }
    return std::nullopt;
}

Result<BpsvTable> parseBpsv(QByteArrayView data)
{
    const auto text = decodeText(data, QLatin1StringView("BPSV table"));
    if (!text)
        return text.error();

    BpsvTable table;
    bool haveHeader = false;
    const QList<QStringView> lines = splitLines(*text);
    for (qsizetype index = 0; index < lines.size(); ++index) {
        const QStringView line = lines.at(index);
        const qsizetype lineNumber = index + 1;
        if (line.isEmpty())
            continue;
        if (line.startsWith(u'#')) {
            if (auto seqn = readSeqn(line, lineNumber)) {
                if (!*seqn)
                    return seqn->error();
                if (table.seqn)
                    return malformed(lineNumber, QStringLiteral("a second seqn line"));
                table.seqn = seqn->value();
            }
            continue;
        }
        const QList<QStringView> cells = line.split(u'|');
        if (!haveHeader) {
            for (const QStringView spec : cells) {
                auto column = parseColumn(spec, lineNumber);
                if (!column)
                    return column.error();
                if (table.columnIndex(column->name))
                    return malformed(lineNumber, QStringLiteral("the column '%1' appears twice").arg(column->name));
                table.columns.append(std::move(column).value());
            }
            haveHeader = true;
            continue;
        }
        if (cells.size() != table.columns.size())
            return malformed(lineNumber, QStringLiteral("%1 cells for %2 columns").arg(cells.size()).arg(table.columns.size()));
        QStringList row;
        row.reserve(cells.size());
        for (qsizetype i = 0; i < cells.size(); ++i) {
            const QStringView cell = cells.at(i);
            const BpsvColumn &column = table.columns.at(i);
            // An empty cell (`||`) is allowed in every column; whether a field
            // may be empty is for the reader of the table to decide.
            if (!cell.isEmpty()) {
                const bool valid = column.type == BpsvType::Hex   ? isHexCell(cell, column.width)
                                   : column.type == BpsvType::Dec ? isDecCell(cell, column.width)
                                                                  : true;
                if (!valid)
                    return malformed(lineNumber, QStringLiteral("'%1' is not a valid %2 cell")
                                                     .arg(cell.left(64), column.name));
            }
            row.append(cell.toString());
        }
        table.rows.append(std::move(row));
    }
    if (!haveHeader)
        return makeError(ErrorKind::Malformed, QStringLiteral("BPSV table has no header line"));
    return table;
}

} // namespace tavern
