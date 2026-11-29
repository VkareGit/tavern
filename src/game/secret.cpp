// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7 ("Karta: logowanie Battle.net i token"); see
// secret.h for why these types look the way they do.

#include "secret.h"

#include <openssl/crypto.h>

#include <cstring>
#include <utility>

namespace tavern::game {

void wipe(void *data, std::size_t size) noexcept
{
    // OPENSSL_cleanse exists so that a store the program never reads again
    // is not optimised away, which a plain memset may be.
    if (data && size)
        OPENSSL_cleanse(data, size);
}

SecretBytes::SecretBytes(std::size_t capacity)
    : m_data(capacity ? std::make_unique<unsigned char[]>(capacity) : nullptr), m_capacity(capacity)
{
}

SecretBytes::~SecretBytes()
{
    release();
}

SecretBytes::SecretBytes(SecretBytes &&other) noexcept
    : m_data(std::move(other.m_data)), m_size(std::exchange(other.m_size, 0)),
      m_capacity(std::exchange(other.m_capacity, 0))
{
}

SecretBytes &SecretBytes::operator=(SecretBytes &&other) noexcept
{
    if (this != &other) {
        release();
        m_data = std::move(other.m_data);
        m_size = std::exchange(other.m_size, 0);
        m_capacity = std::exchange(other.m_capacity, 0);
    }
    return *this;
}

void SecretBytes::release() noexcept
{
    // The whole capacity, not only the used part: a library call that
    // filled the buffer may have written past the final size.
    wipe(m_data.get(), m_capacity);
    m_data.reset();
    m_size = 0;
    m_capacity = 0;
}

void SecretBytes::append(unsigned char byte)
{
    if (m_size >= m_capacity)
        qFatal("tavern::game::SecretBytes: append past the capacity");
    m_data[m_size++] = byte;
}

void SecretBytes::append(std::span<const unsigned char> bytes)
{
    if (bytes.size() > m_capacity - m_size)
        qFatal("tavern::game::SecretBytes: append past the capacity");
    if (!bytes.empty())
        std::memcpy(m_data.get() + m_size, bytes.data(), bytes.size());
    m_size += bytes.size();
}

void SecretBytes::setSize(std::size_t size)
{
    if (size > m_capacity)
        qFatal("tavern::game::SecretBytes: size past the capacity");
    m_size = size;
}

} // namespace tavern::game
