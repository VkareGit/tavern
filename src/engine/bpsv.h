// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// BPSV, the pipe-separated tables the patch service answers with
// (`versions`, `cdns`). Written from the public source
// https://cascette-rs.readthedocs.io/en/latest/formats/bpsv.html, checked
// against the synthetic builds of tests/synthetic and the responses in a
// recording of build 37.0.2.256589.255790-eu ($TAVERN_RECORDINGS,
// build/recordings by default; not in the repository).
//
// The parser checks the whole table's syntax: the header, the cell count of
// every row and every cell against its column's type. It does not decide
// which fields a table must have; that is the job of the typed readers in
// versionservice.h, which know what `versions` and `cdns` mean.

#include <QAnyStringView>
#include <QByteArrayView>
#include <QList>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include <optional>

#include "result.h"

namespace tavern {

enum class BpsvType : quint8 {
    // STRING:n, text of any length (the width is not a limit in practice:
    // every recorded STRING column says 0).
    String,
    // HEX:n, n bytes written as 2n hex digits, or an empty cell.
    Hex,
    // DEC:n, a decimal number that fits in n bytes, or an empty cell.
    Dec,
};

struct BpsvColumn {
    QString name;
    BpsvType type = BpsvType::String;
    int width = 0;
};

struct BpsvTable {
    // The `## seqn = N` line: the table's sequence number, if present.
    std::optional<quint64> seqn;
    QList<BpsvColumn> columns;
    // One QStringList per data row, one cell per column, in column order.
    QList<QStringList> rows;

    // The position of the column called `name` (names are case-sensitive),
    // or nullopt.
    std::optional<qsizetype> columnIndex(QAnyStringView name) const;
};

// Parses a whole BPSV response. Every failure is an Error: a missing or
// malformed header, a duplicate column name, a row with the wrong number of
// cells, a cell that does not match its column's type, a duplicate seqn line,
// invalid UTF-8 or a response over maxTextSize.
Result<BpsvTable> parseBpsv(QByteArrayView data);

} // namespace tavern
