// SPDX-License-Identifier: GPL-3.0-or-later
// Key=Value line handling for client.config and options.txt (card doc-8 F5,
// F7); see keyvaluelines.h.

#include "keyvaluelines.h"

namespace tavern::game {

QByteArrayList splitLines(QByteArrayView text)
{
    QByteArrayList lines;
    qsizetype start = 0;
    while (start < text.size()) {
        qsizetype end = text.indexOf('\n', start);
        if (end < 0)
            end = text.size();
        QByteArrayView line = text.sliced(start, end - start);
        if (line.endsWith('\r'))
            line.chop(1);
        lines.append(line.toByteArray());
        start = end + 1;
    }
    return lines;
}

std::optional<QByteArrayView> keyOf(QByteArrayView line)
{
    const qsizetype equals = line.indexOf('=');
    if (equals < 0)
        return std::nullopt;
    return line.first(equals).trimmed();
}

bool hasKey(QByteArrayView line, QByteArrayView key)
{
    const auto found = keyOf(line);
    return found && found->size() == key.size() && found->compare(key, Qt::CaseInsensitive) == 0;
}

} // namespace tavern::game
