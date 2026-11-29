// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Holders for the login token and everything that is as good as the token
// (the key, the encrypted file contents). Written from card doc-7 ("Karta:
// logowanie Battle.net i token"), fact 4, and task 34: the token is the only
// secret Tavern keeps and must never reach a log, an error message, --json
// output or a process argument.
//
// Both types are move-only, so there is never a second copy to forget to
// wipe, and wipe their buffer when destroyed. The buffer has a fixed
// capacity chosen when it is made, so it never reallocates and leaves no
// stale copy in freed memory. Neither type converts to QString, QByteArray
// or bool, and printing one with QDebug or a std::ostream is a compile
// error: the only way to reach the bytes is an explicit call whose name says
// what it is for.

#include <QtGlobal>

#include <cstddef>
#include <iosfwd>
#include <memory>
#include <span>

class QDebug;

namespace tavern::game {

// Overwrites `size` bytes at `data` in a way the compiler may not drop.
void wipe(void *data, std::size_t size) noexcept;

class SecretBytes {
public:
    SecretBytes() = default;
    // An empty buffer that can hold up to `capacity` bytes.
    explicit SecretBytes(std::size_t capacity);
    ~SecretBytes();

    SecretBytes(SecretBytes &&other) noexcept;
    SecretBytes &operator=(SecretBytes &&other) noexcept;
    SecretBytes(const SecretBytes &) = delete;
    SecretBytes &operator=(const SecretBytes &) = delete;

    // Appending past the capacity is a programming error (the capacity is
    // always computed from the input), so it stops the program.
    void append(unsigned char byte);
    void append(std::span<const unsigned char> bytes);
    // Sets the size after a library wrote into writableBuffer() directly.
    void setSize(std::size_t size);

    std::size_t size() const noexcept { return m_size; }
    std::size_t capacity() const noexcept { return m_capacity; }
    bool isEmpty() const noexcept { return m_size == 0; }

    // The bytes, for the code that encrypts or writes them.
    std::span<const unsigned char> bytes() const noexcept { return {m_data.get(), m_size}; }
    // The whole capacity, for a library call that fills the buffer.
    unsigned char *writableBuffer() noexcept { return m_data.get(); }

private:
    void release() noexcept;

    std::unique_ptr<unsigned char[]> m_data;
    std::size_t m_size = 0;
    std::size_t m_capacity = 0;
};

// The value of the login callback's ST field, as UTF-8: exactly the text the
// game decrypts from <game dir>/token. Made only by tokenFromCallback().
class LoginToken {
public:
    LoginToken(LoginToken &&) noexcept = default;
    LoginToken &operator=(LoginToken &&) noexcept = default;
    LoginToken(const LoginToken &) = delete;
    LoginToken &operator=(const LoginToken &) = delete;

    std::size_t size() const noexcept { return m_utf8.size(); }

    // The UTF-8 bytes, for the cipher only. Never log or format them.
    std::span<const unsigned char> utf8ForEncryption() const noexcept { return m_utf8.bytes(); }

private:
    explicit LoginToken(SecretBytes utf8) : m_utf8(std::move(utf8)) {}
    friend class LoginTokenFactory;

    SecretBytes m_utf8;
};

// Printing is refused at compile time; tests/game proves it with requires.
QDebug operator<<(QDebug, const SecretBytes &) = delete;
QDebug operator<<(QDebug, const LoginToken &) = delete;
std::ostream &operator<<(std::ostream &, const SecretBytes &) = delete;
std::ostream &operator<<(std::ostream &, const LoginToken &) = delete;

} // namespace tavern::game
