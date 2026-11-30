// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Errors as values for the game area (token, client.config, the game's own
// home). Written for the cards doc-7 ("Karta: logowanie Battle.net i token")
// and doc-8 ("Karta: uruchomienie gry").
//
// The engine's Result (src/engine/result.h) has no kind for a failed file
// operation and no kind for "this address is not a login callback", and both
// are what callers here branch on: the login window keeps browsing on
// NotCallback, and a FileError is shown with its path. So this area has its
// own small kind list and result type of the same shape.
//
// No message built here contains a token, a key or a ciphertext, only fixed
// text, paths and system error strings; tests/game checks that.

#include <QString>
#include <QtGlobal>

#include <optional>
#include <utility>

namespace tavern::game {

enum class GameError : quint8 {
    // The address is not a login callback at all (a page of the login site,
    // the account-linking page). Not a failure of the login: the browser
    // keeps going and nothing is written.
    NotCallback,
    // A callback, but the field asked for is missing or empty; a file or
    // directory that has to exist does not.
    NotFound,
    // A field that must appear once appears more than once.
    Ambiguous,
    // The input breaks its format: a bad percent escape, invalid UTF-8.
    Malformed,
    // The input is larger than the limit for it.
    TooLarge,
    // A value this profile does not know: a region, a locale, a user name
    // whose bytes are not UTF-8.
    Unsupported,
    // A file system operation failed (open, write, fsync, rename, unlink).
    FileError,
    // libcrypto refused an operation; nothing was written.
    CryptoError,
    // A file or directory Tavern did not make is where Tavern would act
    // (a token file it did not write, a directory that is not a game
    // directory): it is left as it is (DRAFT-41).
    NotTavern,
    // The folder of the game directory was moved while the call waited for
    // its lock (tokenplace.h, third review T13): nothing was changed; the
    // caller resolves the folder again.
    Moved,
};

struct Failure {
    GameError kind = GameError::Malformed;
    QString message;
};

inline Failure makeFailure(GameError kind, QString message)
{
    return Failure{kind, std::move(message)};
}

// A short stable name for each kind, for --json output.
inline QString nameOf(GameError kind)
{
    switch (kind) {
    case GameError::NotCallback:
        return QStringLiteral("not-callback");
    case GameError::NotFound:
        return QStringLiteral("not-found");
    case GameError::Ambiguous:
        return QStringLiteral("ambiguous");
    case GameError::Malformed:
        return QStringLiteral("malformed");
    case GameError::TooLarge:
        return QStringLiteral("too-large");
    case GameError::Unsupported:
        return QStringLiteral("unsupported");
    case GameError::FileError:
        return QStringLiteral("file-error");
    case GameError::CryptoError:
        return QStringLiteral("crypto-error");
    case GameError::NotTavern:
        return QStringLiteral("not-tavern");
    case GameError::Moved:
        return QStringLiteral("moved");
    }
    return QStringLiteral("unknown");
}

template <typename T>
class [[nodiscard]] GameResult {
public:
    GameResult(T value) : m_value(std::move(value)) {}
    GameResult(Failure failure) : m_failure(std::move(failure)) {}

    bool ok() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    // Reading the value of a failed result is a programming error. The
    // message is deliberately not printed: it is safe, but a value-less
    // abort should not depend on that.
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
    const T *operator->() const { return &value(); }
    T *operator->() { return &value(); }

    const Failure &failure() const
    {
        if (m_value)
            qFatal("tavern::game::GameResult: failure() called on a successful result");
        return m_failure;
    }

private:
    void requireValue() const
    {
        if (!m_value)
            qFatal("tavern::game::GameResult: value() called on a failed result");
    }

    std::optional<T> m_value;
    Failure m_failure;
};

template <>
class [[nodiscard]] GameResult<void> {
public:
    GameResult() = default;
    GameResult(Failure failure) : m_failed(true), m_failure(std::move(failure)) {}

    bool ok() const noexcept { return !m_failed; }
    explicit operator bool() const noexcept { return ok(); }

    const Failure &failure() const
    {
        if (!m_failed)
            qFatal("tavern::game::GameResult: failure() called on a successful result");
        return m_failure;
    }

private:
    bool m_failed = false;
    Failure m_failure;
};

using GameStatus = GameResult<void>;

} // namespace tavern::game
