// SPDX-License-Identifier: GPL-3.0-or-later
#include "blteencoder.h"

#include <QPair>
#include <QtGlobal>

#include "deflate.h"

namespace tavern::test {

namespace {

void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int shift = 8 * (width - 1); shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

std::optional<qint64> sizeOf(QByteArrayView text)
{
    qint64 unit = 1;
    if (text.endsWith('K')) {
        unit = 1024;
        text.chop(1);
    } else if (text.endsWith('M')) {
        unit = 1024 * 1024;
        text.chop(1);
    }
    bool ok = false;
    const qint64 value = text.toLongLong(&ok);
    if (!ok || value <= 0)
        return std::nullopt;
    return value * unit;
}

std::optional<BlteBlock> blockOf(QByteArrayView text)
{
    const qsizetype equals = text.indexOf('=');
    if (equals < 1)
        return std::nullopt;
    const QByteArrayView sizePart = text.first(equals);
    QByteArrayView modePart = text.sliced(equals + 1);
    BlteBlock block;
    if (modePart == "n")
        block.mode = 'N';
    else if (modePart == "z" || (modePart.startsWith("z:") && modePart.size() > 2))
        block.mode = 'Z';
    else
        return std::nullopt;
    if (sizePart == "*") {
        block.size = -1;
        return block;
    }
    const qsizetype star = sizePart.indexOf('*');
    const auto size = sizeOf(star < 0 ? sizePart : sizePart.first(star));
    if (!size)
        return std::nullopt;
    block.size = *size;
    if (star >= 0) {
        const QByteArrayView count = sizePart.sliced(star + 1);
        if (count.isEmpty()) {
            block.count = -1;
        } else {
            bool ok = false;
            block.count = count.toLongLong(&ok);
            if (!ok || block.count <= 0)
                return std::nullopt;
        }
    }
    return block;
}

QByteArray sizeText(qint64 size)
{
    if (size % (1024 * 1024) == 0)
        return QByteArray::number(size / (1024 * 1024)) + 'M';
    if (size % 1024 == 0)
        return QByteArray::number(size / 1024) + 'K';
    return QByteArray::number(size);
}

} // namespace

std::optional<QList<BlteBlock>> parseEspec(QByteArrayView espec)
{
    if (!espec.startsWith("b:"))
        return std::nullopt;
    QByteArrayView body = espec.sliced(2);
    QList<QByteArrayView> parts;
    if (body.startsWith('{')) {
        if (!body.endsWith('}'))
            return std::nullopt;
        body = body.sliced(1, body.size() - 2);
        qsizetype from = 0;
        for (qsizetype at = 0; at <= body.size(); ++at) {
            if (at == body.size() || body[at] == ',') {
                parts.append(body.sliced(from, at - from));
                from = at + 1;
            }
        }
    } else {
        parts.append(body);
    }
    QList<BlteBlock> blocks;
    for (const QByteArrayView part : std::as_const(parts)) {
        const auto block = blockOf(part);
        if (!block)
            return std::nullopt;
        // Nothing can follow a block that runs to the end.
        if (!blocks.isEmpty() && (blocks.last().size < 0 || blocks.last().count < 0))
            return std::nullopt;
        blocks.append(*block);
    }
    if (blocks.isEmpty())
        return std::nullopt;
    return blocks;
}

BlteEncoded encodeBlte(QByteArrayView content, QByteArrayView espec)
{
    const auto blocks = parseEspec(espec);
    if (!blocks)
        qFatal("synthetic build: the ESpec %s is outside the supported subset", QByteArray(espec).constData());
    QList<QPair<QByteArrayView, char>> parts;
    qsizetype at = 0;
    for (const BlteBlock &block : *blocks) {
        for (qint64 n = 0; block.count < 0 || n < block.count; ++n) {
            if (at >= content.size())
                break;
            const qsizetype size = block.size < 0 ? content.size() - at : std::min<qsizetype>(qsizetype(block.size), content.size() - at);
            parts.append({content.sliced(at, size), block.mode});
            at += size;
        }
    }
    if (at < content.size())
        qFatal("synthetic build: %lld bytes left after the blocks of %s", static_cast<long long>(content.size() - at),
               QByteArray(espec).constData());
    if (parts.isEmpty())
        parts.append({content, blocks->first().mode});

    BlteEncoded encoded;
    QByteArray table, body;
    for (const auto &[part, mode] : std::as_const(parts)) {
        const QByteArray chunk = QByteArray(1, mode) + (mode == 'Z' ? zlibStream(part) : part.toByteArray());
        appendBe(table, quint64(chunk.size()), 4);
        appendBe(table, quint64(part.size()), 4);
        const Md5 sum = md5Of(chunk);
        table.append(reinterpret_cast<const char *>(sum.data()), qsizetype(sum.size()));
        body += chunk;
        encoded.modes += QLatin1Char(mode);
    }
    QByteArray header("BLTE");
    appendBe(header, quint64(12 + table.size()), 4);
    header.append('\x0f');
    appendBe(header, quint64(parts.size()), 3);
    header += table;
    encoded.encodingKey = md5Of(header);
    encoded.object = header + body;
    return encoded;
}

QByteArray especOfChunks(const QList<QPair<qint64, char>> &chunks)
{
    const auto modeText = [](char mode) { return QByteArray(1, mode == 'Z' ? 'z' : 'n'); };
    QList<QByteArray> blocks;
    // Every chunk but the last folded into runs; the last is "the rest".
    const qsizetype fixed = chunks.size() - 1;
    for (qsizetype i = 0; i < fixed;) {
        qsizetype run = 1;
        while (i + run < fixed && chunks.at(i + run) == chunks.at(i))
            ++run;
        blocks.append(sizeText(chunks.at(i).first) + (run > 1 ? "*" + QByteArray::number(run) : QByteArray()) + "="
                      + modeText(chunks.at(i).second));
        i += run;
    }
    if (!chunks.isEmpty())
        blocks.append("*=" + modeText(chunks.last().second));
    return "b:{" + blocks.join(',') + "}";
}

} // namespace tavern::test
