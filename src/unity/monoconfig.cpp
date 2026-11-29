// SPDX-License-Identifier: GPL-3.0-or-later
// Written from stubs/stubgen.py's block markers and regular expression; see
// monoconfig.h.

#include "monoconfig.h"

#include <QString>

#include <cctype>

namespace tavern::unity {

std::optional<QByteArray> withoutDllmapBlock(QByteArrayView config)
{
    QByteArray text = config.toByteArray();
    const QByteArrayView begin(dllmapBegin), end(dllmapEnd);
    for (;;) {
        const qsizetype at = text.indexOf(begin);
        if (at < 0)
            return text;
        const qsizetype close = text.indexOf(end, at + begin.size());
        if (close < 0)
            return std::nullopt;
        qsizetype from = at;
        while (from > 0 && (text.at(from - 1) == ' ' || text.at(from - 1) == '\t'))
            --from;
        if (from > 0 && text.at(from - 1) == '\n')
            --from;
        qsizetype to = close + end.size();
        while (to < text.size() && (text.at(to) == ' ' || text.at(to) == '\t'))
            ++to;
        text.remove(from, to - from);
    }
}

std::optional<QByteArray> withDllmapBlock(QByteArrayView config, const QStringList &lines)
{
    auto text = withoutDllmapBlock(config);
    if (!text)
        return std::nullopt;
    // `<configuration\b[^>]*>`, as stubgen.py looks for it.
    qsizetype at = 0;
    for (;;) {
        at = text->indexOf("<configuration", at);
        if (at < 0)
            return std::nullopt;
        const qsizetype after = at + qsizetype(sizeof("<configuration") - 1);
        const char next = after < text->size() ? text->at(after) : '\0';
        if (!(std::isalnum(static_cast<unsigned char>(next)) || next == '_'))
            break;
        at = after;
    }
    const qsizetype close = text->indexOf('>', at);
    if (close < 0)
        return std::nullopt;
    QByteArray block = "\n\t" + QByteArray(dllmapBegin);
    for (const QString &line : lines)
        block += "\n\t" + line.toUtf8();
    block += "\n\t" + QByteArray(dllmapEnd);
    text->insert(close + 1, block);
    return text;
}

std::optional<QStringList> dllmapBlockLines(QByteArrayView config)
{
    const qsizetype at = config.indexOf(QByteArrayView(dllmapBegin));
    if (at < 0)
        return std::nullopt;
    const qsizetype start = at + qsizetype(sizeof(dllmapBegin) - 1);
    const qsizetype close = config.indexOf(QByteArrayView(dllmapEnd), start);
    if (close < 0)
        return std::nullopt;
    QStringList lines;
    for (const QByteArray &line : config.sliced(start, close - start).toByteArray().split('\n')) {
        const QByteArray trimmed = line.trimmed();
        if (!trimmed.isEmpty())
            lines.append(QString::fromUtf8(trimmed));
    }
    return lines;
}

} // namespace tavern::unity
