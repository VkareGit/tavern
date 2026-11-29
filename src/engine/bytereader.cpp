// SPDX-License-Identifier: GPL-3.0-or-later
#include "bytereader.h"

namespace tavern {

namespace {

// The only place in the reader that turns an offset and a length into a view
// of the buffer; every read, skip, sub-reader and slice comes through here.
//
// The bounds check never adds the two numbers: `offset + length` could wrap
// for a hostile length, so the check is written as "the offset is inside the
// buffer, and the length fits in what is left after it", which only
// subtracts a value already known to be no larger. Both arguments have been
// checked to be non-negative by the caller (toCount, or the reader's own
// position, which never goes negative).
std::optional<QByteArrayView> checkedSlice(QByteArrayView data, qsizetype offset, qsizetype length) noexcept
{
    if (offset < 0 || length < 0 || offset > data.size() || length > data.size() - offset)
        return std::nullopt;
    return data.sliced(offset, length);
}

// Decodes `bytes` as an unsigned integer, most significant byte first. Each
// byte goes through quint8 first, because char is signed on this platform
// and a byte of 0xFF must not be sign-extended into the bits above it.
quint64 decodeBigEndian(QByteArrayView bytes) noexcept
{
    quint64 value = 0;
    for (const char byte : bytes)
        value = (value << 8) | static_cast<quint8>(byte);
    return value;
}

quint64 decodeLittleEndian(QByteArrayView bytes) noexcept
{
    quint64 value = 0;
    for (qsizetype i = bytes.size(); i > 0; --i)
        value = (value << 8) | static_cast<quint8>(bytes.at(i - 1));
    return value;
}

} // namespace

void ByteReader::fail(ReadError error) noexcept
{
    // Only the first failure is kept: it says where the data went wrong, and
    // the failures after it are consequences of that one.
    if (m_error != ReadError::None)
        return;
    m_error = error;
    m_errorOffset = m_offset;
}

std::optional<QByteArrayView> ByteReader::failView(ReadError error)
{
    fail(error);
    return std::nullopt;
}

std::optional<ByteReader> ByteReader::failReader(ReadError error)
{
    fail(error);
    return std::nullopt;
}

std::optional<QByteArrayView> ByteReader::take(qsizetype length)
{
    if (!ok())
        return std::nullopt;
    const auto view = checkedSlice(m_data, m_offset, length);
    if (!view)
        return failView(ReadError::OutOfRange);
    // checkedSlice has proven length <= size - offset, so this cannot pass
    // the end of the buffer or overflow.
    m_offset += length;
    return view;
}

std::optional<ByteReader> ByteReader::sliceAt(qsizetype offset, qsizetype length)
{
    if (!ok())
        return std::nullopt;
    const auto view = checkedSlice(m_data, offset, length);
    if (!view)
        return failReader(ReadError::OutOfRange);
    return ByteReader(*view);
}

std::optional<quint64> ByteReader::uintBe(int width)
{
    if (width < 1 || width > 8) {
        fail(ReadError::InvalidArgument);
        return std::nullopt;
    }
    const auto view = take(width);
    return view ? std::optional<quint64>(decodeBigEndian(*view)) : std::nullopt;
}

std::optional<quint64> ByteReader::uintLe(int width)
{
    if (width < 1 || width > 8) {
        fail(ReadError::InvalidArgument);
        return std::nullopt;
    }
    const auto view = take(width);
    return view ? std::optional<quint64>(decodeLittleEndian(*view)) : std::nullopt;
}

namespace {

// Narrows a decoded value to the type of a fixed-width read. The width read
// guarantees the value fits, so the cast never drops bits.
template <typename T>
std::optional<T> narrow(std::optional<quint64> value) noexcept
{
    return value ? std::optional<T>(static_cast<T>(*value)) : std::nullopt;
}

} // namespace

std::optional<quint8> ByteReader::u8() { return narrow<quint8>(uintBe(1)); }
std::optional<quint16> ByteReader::u16be() { return narrow<quint16>(uintBe(2)); }
std::optional<quint16> ByteReader::u16le() { return narrow<quint16>(uintLe(2)); }
std::optional<quint32> ByteReader::u32be() { return narrow<quint32>(uintBe(4)); }
std::optional<quint32> ByteReader::u32le() { return narrow<quint32>(uintLe(4)); }
std::optional<quint64> ByteReader::u40be() { return uintBe(5); }
std::optional<quint64> ByteReader::u64be() { return uintBe(8); }
std::optional<quint64> ByteReader::u64le() { return uintLe(8); }

std::optional<QByteArrayView> ByteReader::cString()
{
    if (!ok())
        return std::nullopt;
    const qsizetype terminator = m_data.indexOf('\0', m_offset);
    if (terminator < 0)
        return failView(ReadError::Unterminated);
    // indexOf searched from the current position, so terminator >= m_offset
    // and the text before it lies inside the buffer.
    const auto text = take(terminator - m_offset);
    if (!text || !skip(1))
        return std::nullopt;
    return text;
}

} // namespace tavern
