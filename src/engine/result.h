// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Errors as values, for the whole engine. Every operation that can fail on
// data from outside (a server response, a file, a manifest) returns a
// Result<T>: either the value or an Error saying what was wrong. Nothing in
// the engine throws for control flow, so a malformed input can only ever
// produce an Error, never an exception escaping into the caller or a crash.
//
// C++20 has no std::expected, so this is the one small stand-in for it.
// It is [[nodiscard]], so with -Werror a caller cannot drop a failure on the
// floor by accident.
//
// Written from no outside source: errors as values are the project's own
// design, made with the first parsers (the version tables, the configs and
// BLTE of https://wowdev.wiki/TACT) so that hostile input from the servers
// ends as an Error; the shape follows the C++23 std::expected it stands in
// for (https://en.cppreference.com/w/cpp/utility/expected).

#include <QString>
#include <QtGlobal>

#include <optional>
#include <utility>

namespace tavern {

// What kind of failure an Error is. Callers branch on the kind, not on the
// message: a Mismatch on a download means "try the next host", an
// Unsupported means "this build needs code we do not have", and so on.
enum class ErrorKind : quint8 {
    // The input breaks the format: truncated, out of range, inconsistent.
    Malformed,
    // The input is well formed but uses a variant this profile does not
    // implement (a BLTE mode, a table format, a config layout).
    Unsupported,
    // A checksum, a key or an expected size did not match the data.
    Mismatch,
    // Something asked for (a region, a field) is not there.
    NotFound,
    // Something asked for is there more than once, so there is no single
    // answer.
    Ambiguous,
    // The input or something it declares is larger than the limit for it.
    TooLarge,
    // A local file or directory could not be created, read, written or
    // renamed: the fault is here, not in the data.
    Io,
    // A server could not be reached, or kept failing after every retry and
    // mirror (a timeout, a stall, a refused or broken connection, a 5xx):
    // the data may be fine, the way to it is not. Worth trying again later.
    Network,
};

struct Error {
    ErrorKind kind = ErrorKind::Malformed;
    QString message;

    // The same error with `context` in front, for callers that add where it
    // happened ("build config: ...") without losing the kind.
    Error within(const QString &context) const
    {
        return Error{kind, context + QLatin1String(": ") + message};
    }
};

inline Error makeError(ErrorKind kind, QString message)
{
    return Error{kind, std::move(message)};
}

template <typename T>
class [[nodiscard]] Result {
public:
    Result(T value) : m_value(std::move(value)) {}
    Result(Error error) : m_error(std::move(error)) {}

    bool ok() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    // Reading the value of a failed Result is a programming error, not a data
    // error, so it stops the program instead of returning garbage.
    const T &value() const &
    {
        requireValue();
        return *m_value;
    }
    T &value() &
    {
        requireValue();
        return *m_value;
    }
    T &&value() &&
    {
        requireValue();
        return std::move(*m_value);
    }
    const T &operator*() const & { return value(); }
    T &operator*() & { return value(); }
    const T *operator->() const { return &value(); }
    T *operator->() { return &value(); }

    const Error &error() const
    {
        if (m_value)
            qFatal("tavern::Result: error() called on a successful result");
        return m_error;
    }

private:
    void requireValue() const
    {
        if (!m_value)
            qFatal("tavern::Result: value() called on a failed result: %s", qUtf8Printable(m_error.message));
    }

    std::optional<T> m_value;
    Error m_error;
};

// A Result with no value: success or an Error.
template <>
class [[nodiscard]] Result<void> {
public:
    Result() = default;
    Result(Error error) : m_failed(true), m_error(std::move(error)) {}

    bool ok() const noexcept { return !m_failed; }
    explicit operator bool() const noexcept { return ok(); }

    const Error &error() const
    {
        if (!m_failed)
            qFatal("tavern::Result: error() called on a successful result");
        return m_error;
    }

private:
    bool m_failed = false;
    Error m_error;
};

using Status = Result<void>;

} // namespace tavern
