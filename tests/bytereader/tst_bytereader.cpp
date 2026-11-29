// SPDX-License-Identifier: GPL-3.0-or-later
// The byte reader's contract: correct values in both byte orders, slices that
// cannot see past their end, and a refusal, never a read, for every request
// that goes beyond the buffer, including lengths chosen to overflow.

#include <QtTest>

#include <cstdint>
#include <limits>

#include "bytereader.h"

using tavern::ByteReader;
using tavern::ReadError;

namespace {

// Builds a buffer from byte values, so tests can spell out 0x00 and 0xFF.
QByteArray bytesOf(std::initializer_list<int> values)
{
    QByteArray data;
    for (const int value : values)
        data.append(static_cast<char>(value));
    return data;
}

// Every operation that consumes a fixed number of bytes, with that number.
// The out-of-range tests run each one on a buffer one byte too short and on
// one that is exactly long enough.
struct Operation {
    const char *name;
    qsizetype width;
    bool (*run)(ByteReader &reader);
};

const Operation operations[] = {
    {"u8", 1, [](ByteReader &r) { return r.u8().has_value(); }},
    {"u16be", 2, [](ByteReader &r) { return r.u16be().has_value(); }},
    {"u16le", 2, [](ByteReader &r) { return r.u16le().has_value(); }},
    {"u32be", 4, [](ByteReader &r) { return r.u32be().has_value(); }},
    {"u32le", 4, [](ByteReader &r) { return r.u32le().has_value(); }},
    {"u40be", 5, [](ByteReader &r) { return r.u40be().has_value(); }},
    {"u64be", 8, [](ByteReader &r) { return r.u64be().has_value(); }},
    {"u64le", 8, [](ByteReader &r) { return r.u64le().has_value(); }},
    {"uintBe(3)", 3, [](ByteReader &r) { return r.uintBe(3).has_value(); }},
    {"uintLe(7)", 7, [](ByteReader &r) { return r.uintLe(7).has_value(); }},
    {"bytes(6)", 6, [](ByteReader &r) { return r.bytes(6).has_value(); }},
    {"array<16>", 16, [](ByteReader &r) { return r.array<16>().has_value(); }},
    {"sub(9)", 9, [](ByteReader &r) { return r.sub(9).has_value(); }},
    {"skip(10)", 10, [](ByteReader &r) { return r.skip(10); }},
    {"cString of 3", 4, [](ByteReader &r) { return r.cString().has_value(); }},
};

} // namespace

class ByteReaderTests : public QObject {
    Q_OBJECT

private slots:
    void readsBigEndian()
    {
        const QByteArray data = bytesOf({0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
                                         0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14});
        ByteReader reader(data);
        QCOMPARE(reader.u8(), std::optional<quint8>(0x01));
        QCOMPARE(reader.u16be(), std::optional<quint16>(0x0203));
        QCOMPARE(reader.u32be(), std::optional<quint32>(0x04050607));
        QCOMPARE(reader.u40be(), std::optional<quint64>(0x08090a0b0cULL));
        QCOMPARE(reader.u64be(), std::optional<quint64>(0x0d0e0f1011121314ULL));
        QVERIFY(reader.atEnd());
        QVERIFY(reader.ok());
    }

    void readsLittleEndian()
    {
        const QByteArray data = bytesOf({0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
                                         0x0d, 0x0e});
        ByteReader reader(data);
        QCOMPARE(reader.u16le(), std::optional<quint16>(0x0201));
        QCOMPARE(reader.u32le(), std::optional<quint32>(0x06050403));
        QCOMPARE(reader.u64le(), std::optional<quint64>(0x0e0d0c0b0a090807ULL));
        QVERIFY(reader.atEnd());
    }

    // char is signed here; a byte of 0x80 or more must not spread its sign
    // into the bits above it.
    void highBytesAreNotSignExtended()
    {
        const QByteArray ones(8, static_cast<char>(0xff));
        ByteReader be(ones);
        QCOMPARE(be.u64be(), std::optional<quint64>(std::numeric_limits<quint64>::max()));
        ByteReader le(ones);
        QCOMPARE(le.u64le(), std::optional<quint64>(std::numeric_limits<quint64>::max()));
        ByteReader forty(ones);
        QCOMPARE(forty.u40be(), std::optional<quint64>(0xffffffffffULL));

        const QByteArray mixed = bytesOf({0x80, 0x7f, 0xfe, 0x01});
        ByteReader reader(mixed);
        QCOMPARE(reader.u16be(), std::optional<quint16>(0x807f));
        QCOMPARE(reader.u16le(), std::optional<quint16>(0x01fe));
    }

    void readsEveryWidth_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<quint64>("bigEndian");
        QTest::addColumn<quint64>("littleEndian");
        QTest::newRow("1") << 1 << quint64(0x81) << quint64(0x81);
        QTest::newRow("2") << 2 << quint64(0x8182) << quint64(0x8281);
        QTest::newRow("3") << 3 << quint64(0x818283) << quint64(0x838281);
        QTest::newRow("4") << 4 << quint64(0x81828384) << quint64(0x84838281);
        QTest::newRow("5") << 5 << quint64(0x8182838485) << quint64(0x8584838281);
        QTest::newRow("6") << 6 << quint64(0x818283848586) << quint64(0x868584838281);
        QTest::newRow("7") << 7 << quint64(0x81828384858687) << quint64(0x87868584838281);
        QTest::newRow("8") << 8 << quint64(0x8182838485868788) << quint64(0x8887868584838281);
    }

    void readsEveryWidth()
    {
        QFETCH(int, width);
        QFETCH(quint64, bigEndian);
        QFETCH(quint64, littleEndian);
        const QByteArray data = bytesOf({0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88});
        ByteReader be(data);
        QCOMPARE(be.uintBe(width), std::optional<quint64>(bigEndian));
        QCOMPARE(be.offset(), qsizetype(width));
        ByteReader le(data);
        QCOMPARE(le.uintLe(width), std::optional<quint64>(littleEndian));
        QCOMPARE(le.offset(), qsizetype(width));
    }

    void refusesWidthsOutsideOneToEight_data()
    {
        QTest::addColumn<int>("width");
        QTest::newRow("0") << 0;
        QTest::newRow("9") << 9;
        QTest::newRow("-1") << -1;
        QTest::newRow("int min") << std::numeric_limits<int>::min();
        QTest::newRow("int max") << std::numeric_limits<int>::max();
    }

    void refusesWidthsOutsideOneToEight()
    {
        QFETCH(int, width);
        const QByteArray data(32, 'x');
        ByteReader be(data);
        QVERIFY(!be.uintBe(width));
        QCOMPARE(be.error(), ReadError::InvalidArgument);
        QCOMPARE(be.offset(), qsizetype(0));
        ByteReader le(data);
        QVERIFY(!le.uintLe(width));
        QCOMPARE(le.error(), ReadError::InvalidArgument);
    }

    void everyOperationStopsAtTheEnd_data()
    {
        QTest::addColumn<int>("index");
        for (int i = 0; i < int(std::size(operations)); ++i)
            QTest::newRow(operations[i].name) << i;
    }

    // Each operation on a buffer one byte short of what it needs fails,
    // reports OutOfRange (or Unterminated for a string) and does not move;
    // on a buffer of exactly the right size it succeeds and lands at the end.
    void everyOperationStopsAtTheEnd()
    {
        QFETCH(int, index);
        const Operation &operation = operations[index];
        // Zero bytes only at the very end, so the string case needs them all.
        QByteArray exact(operation.width, 'a');
        exact[operation.width - 1] = '\0';
        const QByteArray tooShort = exact.left(operation.width - 1);

        ByteReader shortReader(tooShort);
        QVERIFY(!operation.run(shortReader));
        QVERIFY(!shortReader.ok());
        QVERIFY(shortReader.error() == ReadError::OutOfRange || shortReader.error() == ReadError::Unterminated);
        QCOMPARE(shortReader.offset(), qsizetype(0));
        QCOMPARE(shortReader.errorOffset(), qsizetype(0));

        ByteReader exactReader(exact);
        QVERIFY(operation.run(exactReader));
        QVERIFY(exactReader.ok());
        QVERIFY(exactReader.atEnd());
        QCOMPARE(exactReader.remaining(), qsizetype(0));

        // Past the end, after a successful run, the same operation fails.
        QVERIFY(!operation.run(exactReader));
        QCOMPARE(exactReader.errorOffset(), operation.width);
    }

    void emptyReaderRefusesEverything()
    {
        for (const Operation &operation : operations) {
            ByteReader reader;
            QVERIFY2(!operation.run(reader), operation.name);
            QVERIFY2(!reader.ok(), operation.name);
        }
        ByteReader reader;
        QVERIFY(reader.atEnd());
        QCOMPARE(reader.size(), qsizetype(0));
        // Asking for nothing at the end is allowed.
        QVERIFY(reader.bytes(0).has_value());
        QVERIFY(reader.skip(0));
        QVERIFY(reader.ok());
    }

    void failedReadDoesNotMove()
    {
        const QByteArray data = bytesOf({0x01, 0x02, 0x03});
        ByteReader reader(data);
        QVERIFY(reader.u8().has_value());
        QVERIFY(!reader.u32be());
        QCOMPARE(reader.offset(), qsizetype(1));
        QCOMPARE(reader.remaining(), qsizetype(2));
        QCOMPARE(reader.error(), ReadError::OutOfRange);
        QCOMPARE(reader.errorOffset(), qsizetype(1));
    }

    // After one failure every operation fails, even ones that would fit, so
    // a parser never acts on fields read after the data went wrong.
    void failureIsSticky()
    {
        const QByteArray data = bytesOf({0x01, 0x02, 0x03, 0x00});
        ByteReader reader(data);
        QVERIFY(!reader.u64be());
        QVERIFY(!reader.u8());
        QVERIFY(!reader.bytes(1));
        QVERIFY(!reader.skip(0));
        QVERIFY(!reader.sub(1));
        QVERIFY(!reader.slice(0, 1));
        QVERIFY(!reader.cString());
        QVERIFY(!reader.array<1>());
        QCOMPARE(reader.offset(), qsizetype(0));
        // The first error is the one kept.
        QCOMPARE(reader.error(), ReadError::OutOfRange);
    }

    void bytesAreAViewIntoTheBuffer()
    {
        const QByteArray data("abcdef");
        ByteReader reader(data);
        QVERIFY(reader.skip(1));
        const auto view = reader.bytes(3);
        QVERIFY(view.has_value());
        QCOMPARE(*view, QByteArrayView("bcd"));
        QCOMPARE(view->data(), data.constData() + 1);
        const auto zero = reader.bytes(0);
        QVERIFY(zero.has_value());
        QVERIFY(zero->isEmpty());
        QCOMPARE(reader.offset(), qsizetype(4));
    }

    void arrayCopiesFixedRuns()
    {
        const QByteArray data = bytesOf({0xde, 0xad, 0xbe, 0xef, 0x00});
        ByteReader reader(data);
        const auto run = reader.array<4>();
        QVERIFY(run.has_value());
        QCOMPARE(*run, (std::array<quint8, 4>{0xde, 0xad, 0xbe, 0xef}));
        QVERIFY(!reader.array<2>());
        QCOMPARE(reader.offset(), qsizetype(4));
    }

    void subReaderSeesOnlyItsSlice()
    {
        const QByteArray data = bytesOf({0x01, 0x02, 0x03, 0x04, 0x05, 0x06});
        ByteReader reader(data);
        QVERIFY(reader.skip(1));
        auto sub = reader.sub(3);
        QVERIFY(sub.has_value());
        QCOMPARE(reader.offset(), qsizetype(4));
        QCOMPARE(sub->size(), qsizetype(3));
        QCOMPARE(sub->u16be(), std::optional<quint16>(0x0203));
        // The parent still has bytes, but the sub-reader may not reach them.
        QVERIFY(!sub->u16be());
        QCOMPARE(sub->error(), ReadError::OutOfRange);
        // The sub-reader's failure is its own.
        QVERIFY(reader.ok());
        QCOMPARE(reader.u16be(), std::optional<quint16>(0x0506));
    }

    void sliceReadsAtAnOffsetWithoutMoving()
    {
        const QByteArray data("0123456789");
        ByteReader reader(data);
        QVERIFY(reader.skip(7));
        auto slice = reader.slice(2, 3);
        QVERIFY(slice.has_value());
        QCOMPARE(reader.offset(), qsizetype(7));
        QCOMPARE(slice->bytes(3), std::optional<QByteArrayView>("234"));
        QVERIFY(slice->atEnd());

        // A slice of a slice is relative to its own start.
        auto outer = reader.slice(5, 5);
        QVERIFY(outer.has_value());
        auto inner = outer->slice(1, 2);
        QVERIFY(inner.has_value());
        QCOMPARE(inner->bytes(2), std::optional<QByteArrayView>("67"));
        QVERIFY(!outer->slice(4, 2));

        // Empty slices at the very end are fine; one byte past is not.
        QVERIFY(reader.slice(10, 0).has_value());
        QVERIFY(reader.ok());
        QVERIFY(!reader.slice(11, 0));
        QCOMPARE(reader.error(), ReadError::OutOfRange);
    }

    void sliceOutOfRange_data()
    {
        QTest::addColumn<qint64>("offset");
        QTest::addColumn<qint64>("length");
        QTest::newRow("past the end") << qint64(9) << qint64(2);
        QTest::newRow("offset past the end") << qint64(11) << qint64(0);
        QTest::newRow("whole buffer plus one") << qint64(0) << qint64(11);
    }

    void sliceOutOfRange()
    {
        QFETCH(qint64, offset);
        QFETCH(qint64, length);
        const QByteArray data("0123456789");
        ByteReader reader(data);
        QVERIFY(!reader.slice(offset, length));
        QCOMPARE(reader.error(), ReadError::OutOfRange);
        QCOMPARE(reader.offset(), qsizetype(0));
    }

    void cStringStopsAtZero()
    {
        const QByteArray data("abc\0\0de\0f", 9);
        ByteReader reader(data);
        QCOMPARE(reader.cString(), std::optional<QByteArrayView>("abc"));
        const auto empty = reader.cString();
        QVERIFY(empty.has_value());
        QVERIFY(empty->isEmpty());
        QCOMPARE(reader.cString(), std::optional<QByteArrayView>("de"));
        QCOMPARE(reader.offset(), qsizetype(8));
        // "f" has no terminator: the reader refuses and stays before it.
        QVERIFY(!reader.cString());
        QCOMPARE(reader.error(), ReadError::Unterminated);
        QCOMPARE(reader.offset(), qsizetype(8));
    }

    void cStringInsideASubReaderIgnoresZerosBeyondIt()
    {
        const QByteArray data("abc\0", 4);
        ByteReader reader(data);
        auto sub = reader.sub(3);
        QVERIFY(sub.has_value());
        QVERIFY(!sub->cString());
        QCOMPARE(sub->error(), ReadError::Unterminated);
    }

    // Lengths and offsets read from hostile data: negative ones, ones too big
    // for any buffer, and ones picked so that offset + length wraps around to
    // a small number. All are refused before any arithmetic.
    void refusesNegativeAndOverflowingCounts()
    {
        const QByteArray data("0123456789");
        constexpr auto qsizeMax = std::numeric_limits<qsizetype>::max();
        constexpr auto qsizeMin = std::numeric_limits<qsizetype>::min();
        constexpr auto u64Max = std::numeric_limits<quint64>::max();
        // 2^63 turns into qsizetype's minimum if converted carelessly.
        constexpr quint64 signBit = quint64(1) << 63;

        auto expect = [&](auto operation, ReadError error, const char *what) {
            ByteReader reader(data);
            QVERIFY(reader.skip(1));
            QVERIFY2(!operation(reader), what);
            QVERIFY2(reader.error() == error, what);
            QVERIFY2(reader.offset() == 1, what);
            QVERIFY2(reader.remaining() == 9, what);
        };

        expect([](ByteReader &r) { return r.bytes(-1).has_value(); }, ReadError::InvalidArgument, "bytes(-1)");
        expect([](ByteReader &r) { return r.skip(-1); }, ReadError::InvalidArgument, "skip(-1)");
        expect([](ByteReader &r) { return r.sub(-1).has_value(); }, ReadError::InvalidArgument, "sub(-1)");
        expect([&](ByteReader &r) { return r.bytes(qsizeMin).has_value(); }, ReadError::InvalidArgument,
               "bytes(min)");
        expect([&](ByteReader &r) { return r.bytes(u64Max).has_value(); }, ReadError::InvalidArgument,
               "bytes(u64 max)");
        expect([&](ByteReader &r) { return r.bytes(signBit).has_value(); }, ReadError::InvalidArgument,
               "bytes(2^63)");
        expect([&](ByteReader &r) { return r.skip(u64Max); }, ReadError::InvalidArgument, "skip(u64 max)");
        // These convert fine but wrap if added to the offset of 1.
        expect([&](ByteReader &r) { return r.bytes(qsizeMax).has_value(); }, ReadError::OutOfRange,
               "bytes(qsizetype max)");
        expect([&](ByteReader &r) { return r.skip(qsizeMax); }, ReadError::OutOfRange, "skip(qsizetype max)");
        expect([&](ByteReader &r) { return r.sub(qsizeMax).has_value(); }, ReadError::OutOfRange,
               "sub(qsizetype max)");
        // Unsigned 32-bit lengths, as parsers read them from the data.
        expect([](ByteReader &r) { return r.bytes(std::numeric_limits<quint32>::max()).has_value(); },
               ReadError::OutOfRange, "bytes(u32 max)");
        expect([](ByteReader &r) { return r.skip(quint16(10)); }, ReadError::OutOfRange, "skip(u16 10)");

        // Slices: both arguments are checked, and their sum is never formed.
        expect([](ByteReader &r) { return r.slice(-1, 1).has_value(); }, ReadError::InvalidArgument,
               "slice(-1, 1)");
        expect([](ByteReader &r) { return r.slice(0, -1).has_value(); }, ReadError::InvalidArgument,
               "slice(0, -1)");
        expect([&](ByteReader &r) { return r.slice(u64Max, 1).has_value(); }, ReadError::InvalidArgument,
               "slice(u64 max, 1)");
        expect([&](ByteReader &r) { return r.slice(1, signBit).has_value(); }, ReadError::InvalidArgument,
               "slice(1, 2^63)");
        expect([&](ByteReader &r) { return r.slice(qsizeMax, qsizeMax).has_value(); }, ReadError::OutOfRange,
               "slice(max, max)");
        expect([&](ByteReader &r) { return r.slice(1, qsizeMax).has_value(); }, ReadError::OutOfRange,
               "slice(1, max)");
        expect([&](ByteReader &r) { return r.slice(qsizeMax, 1).has_value(); }, ReadError::OutOfRange,
               "slice(max, 1)");
        expect([&](ByteReader &r) { return r.slice(2, qsizeMax - 1).has_value(); }, ReadError::OutOfRange,
               "slice(2, max - 1)");
    }

    void lengthsOfEveryIntegerTypeWork()
    {
        const QByteArray data("0123456789");
        ByteReader reader(data);
        QVERIFY(reader.skip(quint8(1)));
        QVERIFY(reader.skip(qint16(1)));
        QVERIFY(reader.skip(quint32(1)));
        QVERIFY(reader.skip(qint64(1)));
        QVERIFY(reader.skip(quint64(1)));
        QVERIFY(reader.skip(std::size_t(1)));
        QCOMPARE(reader.offset(), qsizetype(6));
        QCOMPARE(reader.slice(quint32(6), quint8(4))->bytes(4), std::optional<QByteArrayView>("6789"));
    }

    void offsetAndRemainingAlwaysAddUp()
    {
        const QByteArray data(37, 'z');
        ByteReader reader(data);
        while (reader.ok()) {
            QCOMPARE(reader.offset() + reader.remaining(), reader.size());
            if (!reader.u32le())
                break;
        }
        QCOMPARE(reader.offset(), qsizetype(36));
        QCOMPARE(reader.errorOffset(), qsizetype(36));
        QCOMPARE(reader.offset() + reader.remaining(), reader.size());
    }
};

QTEST_GUILESS_MAIN(ByteReaderTests)
#include "tst_bytereader.moc"
