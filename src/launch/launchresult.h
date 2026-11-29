// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Errors as values for starting the game (tasks 32 and 33; card doc-8,
// "Karta: uruchomienie gry").
//
// Starting the game fails for reasons the user can act on, and each needs a
// different act: a missing Unity player is fixed by installing it, outdated
// stand-ins by regenerating them, a missing token by logging in. So the kind
// names the missing piece, not the kind of failure (the engine's ErrorKind
// and the game area's GameError say "not found" for all of them), and every
// failure carries the one thing to do about it. The window will translate
// the kind; the message and the action are English base strings.

#include <QString>
#include <QtGlobal>

#include <optional>
#include <utility>

namespace tavern::launch {

enum class LaunchError : quint8 {
    // The directory holds no game: no Bin/Hearthstone_Data/globalgamemanagers.
    GameDataMissing,
    // The game's files are there but cannot be read: the Unity version in
    // the data, or the metadata of a managed DLL, is broken.
    GameDataCorrupt,
    // No Unity player installed by Tavern (no marker), or one of its six
    // files is gone.
    PlayerMissing,
    // The installed player is of another Unity version than the data needs
    // (after a game update that moved to a new Unity).
    PlayerVersionMismatch,
    // A player file differs from what Tavern installed (size, mode or MD5).
    PlayerChanged,
    // No stand-ins installed by Tavern, or one of their libraries is gone.
    StandInMissing,
    // A stand-in library differs from what Tavern installed.
    StandInChanged,
    // The game imports a module or function the installed stand-ins do not
    // cover (a game update added one): they must be generated again.
    StandInsOutdated,
    // Mono's config lacks the dllmap lines that send the game's macOS
    // library names to the stand-ins, or holds other ones.
    DllmapMissing,
    // No client.config in the game directory.
    ClientConfigMissing,
    // client.config names no Battle.net host the game can connect to.
    ClientConfigInvalid,
    // No login token: the game would start and stop at the login.
    TokenMissing,
    // A launch setting is unusable: an unterminated quote in the command
    // prefix, an extra variable without "=", or one Tavern must set itself.
    InvalidSetting,
    // The command prefix names a program that is not in PATH.
    PrefixNotFound,
    // A file or directory could not be read, written or created.
    FileError,
    // The process could not be started at all (exec failed).
    StartFailed,
    // The game directory's lock (installlock.h) is held: the game is being
    // played from it...
    GameRunning,
    // ...it is being installed, updated or repaired...
    InstallRunning,
    // ...or a self-test is running the game from it.
    SelfTestRunning,
};

// A short stable name for each kind, for --json output and tests.
QString nameOf(LaunchError kind);

struct LaunchFailure {
    LaunchError kind = LaunchError::FileError;
    QString message;
    // What to do about it, one sentence.
    QString action;
};

LaunchFailure makeLaunchFailure(LaunchError kind, QString message, QString action = {});

// The action that fits a kind when the caller has nothing more specific.
QString defaultActionFor(LaunchError kind);

template <typename T>
class [[nodiscard]] LaunchResult {
public:
    LaunchResult(T value) : m_value(std::move(value)) {}
    LaunchResult(LaunchFailure failure) : m_failure(std::move(failure)) {}

    bool ok() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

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

    const LaunchFailure &failure() const
    {
        if (m_value)
            qFatal("tavern::launch::LaunchResult: failure() called on a successful result");
        return m_failure;
    }

private:
    void requireValue() const
    {
        if (!m_value)
            qFatal("tavern::launch::LaunchResult: value() called on a failed result: %s",
                   qUtf8Printable(m_failure.message));
    }

    std::optional<T> m_value;
    LaunchFailure m_failure;
};

template <>
class [[nodiscard]] LaunchResult<void> {
public:
    LaunchResult() = default;
    LaunchResult(LaunchFailure failure) : m_failed(true), m_failure(std::move(failure)) {}

    bool ok() const noexcept { return !m_failed; }
    explicit operator bool() const noexcept { return ok(); }

    const LaunchFailure &failure() const
    {
        if (!m_failed)
            qFatal("tavern::launch::LaunchResult: failure() called on a successful result");
        return m_failure;
    }

private:
    bool m_failed = false;
    LaunchFailure m_failure;
};

using LaunchStatus = LaunchResult<void>;

} // namespace tavern::launch
