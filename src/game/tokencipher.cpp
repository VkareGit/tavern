// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-7 ("Karta: logowanie Battle.net i token"), fact 4;
// see tokencipher.h for the derivation.

#include "tokencipher.h"

#include "logincallback.h"

#include <QLatin1StringView>

#include <openssl/evp.h>

#include <limits>
#include <memory>

namespace tavern::game {

namespace {

// Registry.s_entropy: the FieldRVA data behind the field the card names,
// copied by Registry..cctor with RuntimeHelpers.InitializeArray.
constexpr std::array<unsigned char, tokenKeySize> entropy = {0xc8, 0x76, 0xf4, 0xae, 0x4c, 0x95, 0x2e, 0xfe,
                                                             0xf2, 0xfa, 0x0f, 0x54, 0x19, 0xc0, 0x9c, 0x43};
// Encoding.ASCII.GetBytes("someSalt").
constexpr std::array<unsigned char, 8> salt = {'s', 'o', 'm', 'e', 'S', 'a', 'l', 't'};
constexpr std::size_t blockSize = 16;

struct CipherContextDeleter {
    void operator()(EVP_CIPHER_CTX *context) const noexcept { EVP_CIPHER_CTX_free(context); }
};

Failure cryptoFailure(const char *what)
{
    return makeFailure(GameError::CryptoError, QLatin1StringView("token cipher: ") + QLatin1StringView(what));
}

} // namespace

SecretBytes tokenPassword(QStringView userName)
{
    SecretBytes password(tokenKeySize);
    for (std::size_t i = 0; i < tokenKeySize; ++i) {
        unsigned char byte = entropy[i];
        // QString is UTF-16, so index i is the same code unit as C#'s
        // string[i]; (byte)c in C# (conv.u1) keeps the low byte. A character
        // outside the BMP is two units, as in the game.
        if (static_cast<qsizetype>(i) < userName.size())
            byte ^= static_cast<unsigned char>(userName[static_cast<qsizetype>(i)].unicode() & 0xff);
        password.append(byte);
    }
    return password;
}

GameResult<SecretBytes> tokenKey(QStringView userName)
{
    const SecretBytes password = tokenPassword(userName);
    SecretBytes key(tokenKeySize);
    // Rfc2898DeriveBytes(password, salt, 1000).GetBytes(16) is PBKDF2 with
    // HMAC-SHA1.
    const int done = PKCS5_PBKDF2_HMAC(reinterpret_cast<const char *>(password.bytes().data()),
                                       static_cast<int>(password.size()), salt.data(), static_cast<int>(salt.size()),
                                       tokenKeyIterations, EVP_sha1(), static_cast<int>(tokenKeySize),
                                       key.writableBuffer());
    if (done != 1)
        return cryptoFailure("PBKDF2 failed");
    key.setSize(tokenKeySize);
    return key;
}

GameResult<SecretBytes> encryptToken(const LoginToken &token, QStringView userName)
{
    auto key = tokenKey(userName);
    if (!key)
        return key.failure();
    const auto plain = token.utf8ForEncryption();
    if (plain.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) - blockSize)
        return cryptoFailure("the token is too long");

    // RijndaelManaged with Mode=CBC and Padding=PKCS7: always at least one
    // byte of padding, so the result is the next multiple of 16 above the
    // plain text's length.
    SecretBytes out((plain.size() / blockSize + 1) * blockSize);
    const std::array<unsigned char, blockSize> iv{};
    std::unique_ptr<EVP_CIPHER_CTX, CipherContextDeleter> context(EVP_CIPHER_CTX_new());
    if (!context)
        return cryptoFailure("no cipher context");
    if (EVP_EncryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr, key->bytes().data(), iv.data()) != 1)
        return cryptoFailure("AES-128-CBC set-up failed");
    // OpenSSL pads with PKCS#7 unless told otherwise; say it anyway, since
    // the file is unreadable to the game with any other padding.
    if (EVP_CIPHER_CTX_set_padding(context.get(), 1) != 1)
        return cryptoFailure("PKCS#7 padding refused");
    int written = 0;
    if (EVP_EncryptUpdate(context.get(), out.writableBuffer(), &written, plain.data(),
                          static_cast<int>(plain.size())) != 1)
        return cryptoFailure("AES-128-CBC failed");
    int last = 0;
    if (EVP_EncryptFinal_ex(context.get(), out.writableBuffer() + written, &last) != 1)
        return cryptoFailure("AES-128-CBC final block failed");
    out.setSize(static_cast<std::size_t>(written) + static_cast<std::size_t>(last));
    if (out.size() != out.capacity())
        return cryptoFailure("unexpected cipher text length");
    return out;
}

bool isTokenFileFor(std::span<const unsigned char> file, QStringView userName)
{
    if (file.empty() || file.size() % blockSize != 0 || file.size() > maxSavedTokenFileBytes)
        return false;
    auto key = tokenKey(userName);
    if (!key)
        return false;
    const std::array<unsigned char, blockSize> iv{};
    std::unique_ptr<EVP_CIPHER_CTX, CipherContextDeleter> context(EVP_CIPHER_CTX_new());
    if (!context || EVP_DecryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr, key->bytes().data(), iv.data()) != 1
        || EVP_CIPHER_CTX_set_padding(context.get(), 1) != 1)
        return false;
    SecretBytes plain(file.size() + blockSize);
    int written = 0;
    if (EVP_DecryptUpdate(context.get(), plain.writableBuffer(), &written, file.data(), static_cast<int>(file.size())) != 1)
        return false;
    int last = 0;
    // Fails on padding that is not PKCS#7, which is what another key gives
    // (with a chance of about 1 in 256 to pass by accident, which the text
    // check below then catches).
    if (EVP_DecryptFinal_ex(context.get(), plain.writableBuffer() + written, &last) != 1)
        return false;
    plain.setSize(static_cast<std::size_t>(written) + static_cast<std::size_t>(last));
    const auto bytes = plain.bytes();
    if (bytes.empty() || bytes.size() > maxSavedTokenLength)
        return false;
    for (const unsigned char byte : bytes)
        if (byte < 0x20 || byte == 0x7f)
            return false;
    return QByteArrayView(reinterpret_cast<const char *>(bytes.data()), static_cast<qsizetype>(bytes.size())).isValidUtf8();
}

} // namespace tavern::game
