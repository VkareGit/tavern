// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The one way Tavern reads binary data that came from outside: server
// responses, archive indexes, BLTE blocks, game files. Every parser goes
// through ByteReader, so "read past the end of the buffer" is a class of bug
// that is ruled out once, here, instead of in every parser.
//
// Written from no outside source: this is the project's own design, made for
// task 14 ("Czytnik binarny ze sprawdzaniem granic"), so that every parser
// of the formats in cards doc-2 and doc-3 reads through one bounds-checked
// reader. Its byte orders and integer widths are the ones those cards (and
// the recorded files under fixtures/ngdp/) need; tests/bytereader and the
// fuzz harness tests/fuzz/bytereader check the rules below.
//
// The rules a caller can rely on:
//
// - Every read returns an empty std::optional (or false) instead of touching a
//   byte outside the buffer, and every result is [[nodiscard]], so with
//   -Werror a parser cannot ignore a failed read by accident.
// - A failed read does not move the position.
// - The first failure is remembered and every later operation on the same
//   reader fails too. A parser that reads a whole header and checks once at
//   the end can therefore never act on fields read after the data went
//   wrong.
// - Lengths and offsets of any integer type are accepted, including the
//   unsigned 32- and 64-bit values that parsers read from the data itself.
//   A negative value, or one too large for any buffer, is refused before any
//   arithmetic is done with it, and no offset + length sum is ever formed, so
//   a hostile length cannot wrap around to a small one.
// - Views returned by bytes() and cString(), and sub-readers, point into the
//   buffer the reader was built over. That buffer must outlive them.

#include <QByteArrayView>
#include <QtGlobal>

#include <array>
#include <concepts>
#include <cstddef>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace tavern {

// Why a reader failed. Only the first failure is kept.
enum class ReadError : quint8 {
    None,
    // The operation needed more bytes than were left.
    OutOfRange,
    // A length or offset was negative or larger than any buffer can be, or a
    // byte width was outside 1..8.
    InvalidArgument,
    // There was no zero byte before the end of a zero-terminated string.
    Unterminated,
};

// Integer types accepted as a length or an offset. Character types and bool
// are left out on purpose: a char that holds a length is almost always a
// byte read without its sign handled, and std::in_range refuses them anyway.
template <typename T>
concept ByteCount = std::integral<T>
    && !std::same_as<std::remove_cv_t<T>, bool>
    && !std::same_as<std::remove_cv_t<T>, char>
    && !std::same_as<std::remove_cv_t<T>, wchar_t>
    && !std::same_as<std::remove_cv_t<T>, char8_t>
    && !std::same_as<std::remove_cv_t<T>, char16_t>
    && !std::same_as<std::remove_cv_t<T>, char32_t>;

class ByteReader {
public:
    // An empty reader: every read fails with OutOfRange.
    ByteReader() noexcept = default;
    explicit ByteReader(QByteArrayView data) noexcept : m_data(data) {}

    qsizetype size() const noexcept { return m_data.size(); }
    qsizetype offset() const noexcept { return m_offset; }
    qsizetype remaining() const noexcept { return m_data.size() - m_offset; }
    bool atEnd() const noexcept { return m_offset == m_data.size(); }

    // True until the first failed operation.
    bool ok() const noexcept { return m_error == ReadError::None; }
    ReadError error() const noexcept { return m_error; }
    // Where the reader stood when it first failed, for error messages.
    qsizetype errorOffset() const noexcept { return m_errorOffset; }

    [[nodiscard]] std::optional<quint8> u8();
    [[nodiscard]] std::optional<quint16> u16be();
    [[nodiscard]] std::optional<quint16> u16le();
    [[nodiscard]] std::optional<quint32> u32be();
    [[nodiscard]] std::optional<quint32> u32le();
    // TACT stores some sizes as 40-bit big-endian integers (five bytes).
    [[nodiscard]] std::optional<quint64> u40be();
    [[nodiscard]] std::optional<quint64> u64be();
    [[nodiscard]] std::optional<quint64> u64le();

    // An unsigned integer of `width` bytes, 1 to 8. Archive index footers
    // give their field widths in the data, so the width is a runtime value.
    [[nodiscard]] std::optional<quint64> uintBe(int width);
    [[nodiscard]] std::optional<quint64> uintLe(int width);

    // The next `length` bytes, as a view into the buffer.
    template <ByteCount Length>
    [[nodiscard]] std::optional<QByteArrayView> bytes(Length length)
    {
        const auto checked = toCount(length);
        return checked ? take(*checked) : failView(ReadError::InvalidArgument);
    }

    // The next N bytes copied out, for fixed-size fields such as MD5 keys.
    template <std::size_t N>
    [[nodiscard]] std::optional<std::array<quint8, N>> array()
    {
        static_assert(N <= static_cast<std::size_t>(std::numeric_limits<qsizetype>::max()));
        const auto view = take(static_cast<qsizetype>(N));
        if (!view)
            return std::nullopt;
        std::array<quint8, N> result{};
        for (std::size_t i = 0; i < N; ++i)
            result[i] = static_cast<quint8>(view->at(static_cast<qsizetype>(i)));
        return result;
    }

    // A reader over the next `length` bytes; this reader moves past them. The
    // sub-reader cannot see beyond its slice, and its failures are its own:
    // a malformed record inside a block does not poison the block's reader.
    template <ByteCount Length>
    [[nodiscard]] std::optional<ByteReader> sub(Length length)
    {
        const auto view = bytes(length);
        return view ? std::optional<ByteReader>(ByteReader(*view)) : std::nullopt;
    }

    // A reader over `length` bytes starting at `offset` from the start of this
    // reader's buffer, for formats that point at their parts by offset. The
    // position does not move; a slice outside the buffer fails this reader.
    template <ByteCount Offset, ByteCount Length>
    [[nodiscard]] std::optional<ByteReader> slice(Offset offset, Length length)
    {
        const auto checkedOffset = toCount(offset);
        const auto checkedLength = toCount(length);
        if (!checkedOffset || !checkedLength)
            return failReader(ReadError::InvalidArgument);
        return sliceAt(*checkedOffset, *checkedLength);
    }

    // The bytes up to the next zero byte, without it; the zero is consumed.
    [[nodiscard]] std::optional<QByteArrayView> cString();

    // Moves past `length` bytes.
    template <ByteCount Length>
    [[nodiscard]] bool skip(Length length)
    {
        return bytes(length).has_value();
    }

private:
    // Converts a caller's length or offset to qsizetype without wrapping:
    // negative values and values beyond qsizetype's range are refused.
    template <ByteCount T>
    static std::optional<qsizetype> toCount(T value) noexcept
    {
        if (std::cmp_less(value, 0) || !std::in_range<qsizetype>(value))
            return std::nullopt;
        return static_cast<qsizetype>(value);
    }

    std::optional<QByteArrayView> take(qsizetype length);
    std::optional<ByteReader> sliceAt(qsizetype offset, qsizetype length);
    std::optional<QByteArrayView> failView(ReadError error);
    std::optional<ByteReader> failReader(ReadError error);
    void fail(ReadError error) noexcept;

    QByteArrayView m_data;
    qsizetype m_offset = 0;
    ReadError m_error = ReadError::None;
    qsizetype m_errorOffset = 0;
};

} // namespace tavern
