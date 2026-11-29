// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for ByteReader.
//
// The fuzzer's input is split into a payload (the bytes being "parsed") and a
// script of operations: every read, skip, sub-reader, slice and string, with
// lengths that are small, huge, negative or of every integer type. Each
// operation runs on the real reader and on a plain model of what it must do,
// written with 128-bit arithmetic so the model itself cannot overflow. Any
// difference in result, value, position or error traps, so the fuzzer finds
// wrong answers as well as crashes. The payload is kept in a buffer of exactly
// its size, so AddressSanitizer catches even a one-byte over-read.
//
// Run by bin/check; by hand:
//   build/check/fuzz/tests/fuzz/bytereader/fuzz_bytereader -max_total_time=60 build/fuzz-corpus/bytereader

#include <fuzzer/FuzzedDataProvider.h>

#include <QByteArrayView>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <vector>

#include "bytereader.h"

using tavern::ByteReader;
using tavern::ReadError;

namespace {

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            std::fprintf(stderr, "fuzz_bytereader: check failed at line %d: %s\n", __LINE__,   \
                         #condition);                                                          \
            __builtin_trap();                                                                  \
        }                                                                                      \
    } while (false)

// __extension__ keeps -Wpedantic quiet about the compiler's 128-bit integer.
__extension__ typedef __int128 Wide;
constexpr Wide qsizeMax = std::numeric_limits<qsizetype>::max();

// What a reader must look like: where its slice of the payload begins, how
// long it is, how far it has read, and its first error.
struct Model {
    qsizetype base = 0;
    qsizetype size = 0;
    qsizetype offset = 0;
    ReadError error = ReadError::None;
    qsizetype errorOffset = 0;

    bool failed() const { return error != ReadError::None; }

    void fail(ReadError why)
    {
        if (failed())
            return;
        error = why;
        errorOffset = offset;
    }
};

struct Pair {
    ByteReader reader;
    Model model;
};

class Script {
public:
    Script(QByteArrayView payload, FuzzedDataProvider &input) : m_payload(payload), m_input(input)
    {
        m_stack.push_back({ByteReader(payload), Model{0, payload.size()}});
    }

    void run()
    {
        // A bounded number of steps keeps each input fast.
        for (int step = 0; step < 512 && m_input.remaining_bytes() > 0; ++step) {
            runOne(m_input.ConsumeIntegralInRange<int>(0, 17));
            compare(m_stack.back());
        }
        for (const Pair &pair : m_stack)
            compare(pair);
    }

private:
    void compare(const Pair &pair) const
    {
        const ByteReader &reader = pair.reader;
        const Model &model = pair.model;
        CHECK(reader.size() == model.size);
        CHECK(reader.offset() == model.offset);
        CHECK(reader.remaining() == model.size - model.offset);
        CHECK(reader.offset() >= 0 && reader.offset() <= reader.size());
        CHECK(reader.atEnd() == (model.offset == model.size));
        CHECK(reader.ok() == !model.failed());
        CHECK(reader.error() == model.error);
        if (model.failed())
            CHECK(reader.errorOffset() == model.errorOffset);
    }

    // The bytes the model says lie at `offset` of the current reader's slice.
    QByteArrayView expected(const Model &model, qsizetype offset, qsizetype length) const
    {
        return m_payload.sliced(model.base + offset, length);
    }

    // Decides, as the model, whether reading `length` bytes at the current
    // position is allowed, and records the failure if not.
    bool modelTake(Model &model, Wide length)
    {
        if (model.failed())
            return false;
        if (length < 0 || length > qsizeMax) {
            model.fail(ReadError::InvalidArgument);
            return false;
        }
        if (Wide(model.offset) + length > Wide(model.size)) {
            model.fail(ReadError::OutOfRange);
            return false;
        }
        return true;
    }

    template <typename T>
    void fixedRead(std::optional<T> (ByteReader::*read)(), int width, bool bigEndian)
    {
        Pair &pair = m_stack.back();
        const qsizetype before = pair.model.offset;
        const std::optional<T> value = (pair.reader.*read)();
        checkInteger(pair, before, width, bigEndian, value ? std::optional<quint64>(*value) : std::nullopt);
    }

    void checkInteger(Pair &pair, qsizetype before, int width, bool bigEndian, std::optional<quint64> value)
    {
        const bool allowed = modelTake(pair.model, width);
        CHECK(value.has_value() == allowed);
        if (!allowed)
            return;
        quint64 reference = 0;
        const QByteArrayView bytes = expected(pair.model, before, width);
        for (qsizetype i = 0; i < width; ++i) {
            const auto byte = static_cast<quint8>(bytes.at(bigEndian ? i : width - 1 - i));
            reference = (reference << 8) | byte;
        }
        CHECK(*value == reference);
        pair.model.offset += width;
    }

    void variableWidth(bool bigEndian)
    {
        Pair &pair = m_stack.back();
        const int width = m_input.ConsumeIntegralInRange<int>(-2, 10);
        const qsizetype before = pair.model.offset;
        const auto value = bigEndian ? pair.reader.uintBe(width) : pair.reader.uintLe(width);
        if (width < 1 || width > 8) {
            CHECK(!value);
            pair.model.fail(ReadError::InvalidArgument);
            return;
        }
        checkInteger(pair, before, width, bigEndian, value);
    }

    // Calls `use` with a length of a type and size the fuzzer picks: mostly
    // near the space left, sometimes anything at all of a signed or unsigned
    // 64- or 32-bit type, to try every way a length can be hostile.
    template <typename Use>
    void withCount(qsizetype near, Use use)
    {
        switch (m_input.ConsumeIntegralInRange<int>(0, 4)) {
        case 0: use(m_input.ConsumeIntegralInRange<qsizetype>(-2, near + 2)); break;
        case 1: use(m_input.ConsumeIntegral<qint64>()); break;
        case 2: use(m_input.ConsumeIntegral<quint64>()); break;
        case 3: use(m_input.ConsumeIntegral<quint32>()); break;
        default: use(m_input.ConsumeIntegral<qint32>()); break;
        }
    }

    void bytes()
    {
        Pair &pair = m_stack.back();
        withCount(pair.model.size - pair.model.offset, [&](auto length) {
            const qsizetype before = pair.model.offset;
            const auto view = pair.reader.bytes(length);
            const bool allowed = modelTake(pair.model, Wide(length));
            CHECK(view.has_value() == allowed);
            if (!allowed)
                return;
            const auto count = static_cast<qsizetype>(length);
            const QByteArrayView reference = expected(pair.model, before, count);
            CHECK(view->size() == count);
            CHECK(*view == reference);
            // The view must point into the payload, not at a copy.
            CHECK(count == 0 || view->data() == reference.data());
            pair.model.offset += count;
        });
    }

    void skip()
    {
        Pair &pair = m_stack.back();
        withCount(pair.model.size - pair.model.offset, [&](auto length) {
            const bool done = pair.reader.skip(length);
            const bool allowed = modelTake(pair.model, Wide(length));
            CHECK(done == allowed);
            if (allowed)
                pair.model.offset += static_cast<qsizetype>(length);
        });
    }

    void array()
    {
        Pair &pair = m_stack.back();
        const qsizetype before = pair.model.offset;
        const auto run = pair.reader.array<16>();
        const bool allowed = modelTake(pair.model, 16);
        CHECK(run.has_value() == allowed);
        if (!allowed)
            return;
        const QByteArrayView reference = expected(pair.model, before, 16);
        for (qsizetype i = 0; i < 16; ++i)
            CHECK((*run)[static_cast<std::size_t>(i)] == static_cast<quint8>(reference.at(i)));
        pair.model.offset += 16;
    }

    void sub()
    {
        if (m_stack.size() >= 16)
            return;
        Pair &pair = m_stack.back();
        std::optional<Pair> child;
        withCount(pair.model.size - pair.model.offset, [&](auto length) {
            const qsizetype before = pair.model.offset;
            auto reader = pair.reader.sub(length);
            const bool allowed = modelTake(pair.model, Wide(length));
            CHECK(reader.has_value() == allowed);
            if (!allowed)
                return;
            const auto count = static_cast<qsizetype>(length);
            pair.model.offset += count;
            child = Pair{*reader, Model{pair.model.base + before, count}};
        });
        if (child)
            m_stack.push_back(*child);
    }

    void slice()
    {
        if (m_stack.size() >= 16)
            return;
        Pair &pair = m_stack.back();
        std::optional<Pair> child;
        withCount(pair.model.size, [&](auto offset) {
            withCount(pair.model.size, [&](auto length) {
                auto reader = pair.reader.slice(offset, length);
                Model &model = pair.model;
                bool allowed = false;
                if (model.failed()) {
                    allowed = false;
                } else if (Wide(offset) < 0 || Wide(offset) > qsizeMax || Wide(length) < 0
                           || Wide(length) > qsizeMax) {
                    model.fail(ReadError::InvalidArgument);
                } else if (Wide(offset) + Wide(length) > Wide(model.size)) {
                    model.fail(ReadError::OutOfRange);
                } else {
                    allowed = true;
                }
                CHECK(reader.has_value() == allowed);
                if (allowed)
                    child = Pair{*reader, Model{model.base + static_cast<qsizetype>(offset),
                                                static_cast<qsizetype>(length)}};
            });
        });
        if (child)
            m_stack.push_back(*child);
    }

    void cString()
    {
        Pair &pair = m_stack.back();
        Model &model = pair.model;
        const qsizetype before = model.offset;
        const auto text = pair.reader.cString();
        if (model.failed()) {
            CHECK(!text);
            return;
        }
        qsizetype terminator = -1;
        for (qsizetype i = before; i < model.size; ++i) {
            if (m_payload.at(model.base + i) == '\0') {
                terminator = i;
                break;
            }
        }
        if (terminator < 0) {
            CHECK(!text);
            model.fail(ReadError::Unterminated);
            return;
        }
        CHECK(text.has_value());
        CHECK(*text == expected(model, before, terminator - before));
        model.offset = terminator + 1;
    }

    void runOne(int operation)
    {
        switch (operation) {
        case 0: fixedRead(&ByteReader::u8, 1, true); break;
        case 1: fixedRead(&ByteReader::u16be, 2, true); break;
        case 2: fixedRead(&ByteReader::u16le, 2, false); break;
        case 3: fixedRead(&ByteReader::u32be, 4, true); break;
        case 4: fixedRead(&ByteReader::u32le, 4, false); break;
        case 5: fixedRead(&ByteReader::u40be, 5, true); break;
        case 6: fixedRead(&ByteReader::u64be, 8, true); break;
        case 7: fixedRead(&ByteReader::u64le, 8, false); break;
        case 8: variableWidth(true); break;
        case 9: variableWidth(false); break;
        case 10: bytes(); break;
        case 11: skip(); break;
        case 12: array(); break;
        case 13: sub(); break;
        case 14: slice(); break;
        case 15: cString(); break;
        case 16:
            // Back to the enclosing reader, which must be just as it was.
            if (m_stack.size() > 1) {
                compare(m_stack.back());
                m_stack.pop_back();
            }
            break;
        default: break;
        }
    }

    QByteArrayView m_payload;
    FuzzedDataProvider &m_input;
    std::vector<Pair> m_stack;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    FuzzedDataProvider input(data, size);
    // An exactly sized copy: a read one byte past it is an ASan report.
    const std::vector<char> payload =
        input.ConsumeBytes<char>(input.ConsumeIntegralInRange<std::size_t>(0, input.remaining_bytes()));
    Script(QByteArrayView(payload.data(), static_cast<qsizetype>(payload.size())), input).run();
    return 0;
}
