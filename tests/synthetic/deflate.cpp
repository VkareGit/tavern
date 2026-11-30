// SPDX-License-Identifier: GPL-3.0-or-later
#include "deflate.h"

#include <QList>
#include <QtGlobal>

#include <array>

namespace tavern::test {

namespace {

// Bits go into each byte from the least significant end (RFC 1951 3.1.1).
class BitWriter {
public:
    void bits(quint32 value, int count)
    {
        for (int i = 0; i < count; ++i)
            bit((value >> i) & 1u);
    }

    // A Huffman code is sent from its most significant bit (3.1.1).
    void code(quint32 value, int length)
    {
        for (int i = length - 1; i >= 0; --i)
            bit((value >> i) & 1u);
    }

    QByteArray finish()
    {
        if (m_used > 0)
            m_out.append(char(m_byte));
        m_byte = 0;
        m_used = 0;
        return m_out;
    }

private:
    void bit(quint32 value)
    {
        m_byte |= quint8(value << m_used);
        if (++m_used == 8) {
            m_out.append(char(m_byte));
            m_byte = 0;
            m_used = 0;
        }
    }

    QByteArray m_out;
    quint8 m_byte = 0;
    int m_used = 0;
};

// The fixed literal/length code (3.2.6).
void literalOrLength(BitWriter &out, int symbol)
{
    if (symbol <= 143)
        out.code(quint32(0x30 + symbol), 8);
    else if (symbol <= 255)
        out.code(quint32(0x190 + symbol - 144), 9);
    else if (symbol <= 279)
        out.code(quint32(symbol - 256), 7);
    else
        out.code(quint32(0xc0 + symbol - 280), 8);
}

constexpr std::array<int, 29> lengthBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<int, 29> lengthExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<int, 30> distanceBase{1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,    65,    97,    129,
                                           193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<int, 30> distanceExtra{0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void match(BitWriter &out, int length, int distance)
{
    int code = 28;
    while (lengthBase[size_t(code)] > length)
        --code;
    literalOrLength(out, 257 + code);
    out.bits(quint32(length - lengthBase[size_t(code)]), lengthExtra[size_t(code)]);
    int dcode = 29;
    while (distanceBase[size_t(dcode)] > distance)
        --dcode;
    // Distance codes are five bits, sent like Huffman codes.
    out.code(quint32(dcode), 5);
    out.bits(quint32(distance - distanceBase[size_t(dcode)]), distanceExtra[size_t(dcode)]);
}

quint32 adler32(QByteArrayView data)
{
    quint32 a = 1, b = 0;
    for (const char c : data) {
        a = (a + quint8(c)) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

} // namespace

QByteArray zlibStream(QByteArrayView data)
{
    constexpr int window = 32768;
    constexpr int minMatch = 3;
    constexpr int maxMatch = 258;
    constexpr int hashBits = 15;
    BitWriter out;
    out.bits(1, 1); // BFINAL
    out.bits(1, 2); // BTYPE 01: fixed Huffman codes
    // The most recent position of every 3-byte prefix (by hash).
    QList<qsizetype> head(1 << hashBits, -1);
    const auto hash = [&](qsizetype at) {
        const quint32 v = (quint32(quint8(data[at])) << 16) | (quint32(quint8(data[at + 1])) << 8) | quint32(quint8(data[at + 2]));
        return qsizetype((v * 2654435761u) >> (32 - hashBits));
    };
    qsizetype at = 0;
    while (at < data.size()) {
        int length = 0;
        qsizetype from = -1;
        if (at + minMatch <= data.size()) {
            const qsizetype h = hash(at);
            from = head[h];
            head[h] = at;
            if (from >= 0 && at - from <= window) {
                const qsizetype limit = std::min<qsizetype>(maxMatch, data.size() - at);
                while (length < limit && data[from + length] == data[at + length])
                    ++length;
            }
        }
        if (length >= minMatch) {
            match(out, length, int(at - from));
            // Remember the positions inside the match too, so later runs find them.
            for (qsizetype i = at + 1; i < at + length && i + minMatch <= data.size(); ++i)
                head[hash(i)] = i;
            at += length;
        } else {
            literalOrLength(out, quint8(data[at]));
            ++at;
        }
    }
    literalOrLength(out, 256); // end of block
    // CMF 0x78 (deflate, 32 KiB window), FLG 0x9c: no dictionary, check bits.
    QByteArray stream("\x78\x9c", 2);
    stream += out.finish();
    const quint32 sum = adler32(data);
    for (int shift = 24; shift >= 0; shift -= 8)
        stream.append(char((sum >> shift) & 0xff));
    return stream;
}

} // namespace tavern::test
