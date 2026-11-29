#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Derive the Hearthstone token key for any user name and print offline test vectors.

The derivation follows the IL of blizzard.bgsclient.dll (Registry..cctor,
RegistryDarwin.GetEncryptionKey/GetEncryptionIV/.ctor, Encryption.EncryptStringToBytes):

    password = ENTROPY (16 bytes) XOR low byte of each of the first 16 UTF-16
               code units of Environment.UserName
    salt     = ASCII "someSalt"
    key      = PBKDF2-HMAC-SHA1(password, salt, 1000 iterations, 16 bytes)
    file     = AES-128-CBC(key, IV = 16 zero bytes, PKCS#7) of the token as UTF-8

Under the game's Mono runtime Environment.UserName is $USER when that variable
exists (even if empty), otherwise pw_name of getpwuid(getuid()), otherwise
"somebody". Only fictitious names and tokens are used here.

Uses the `cryptography` module when importable, otherwise the `openssl` program.
"""

import hashlib
import json
import os
import pwd
import subprocess

# Registry.s_entropy: the FieldRVA data behind field
# 312F6B7AB096FF1C909E9D8A46EE7AF249AD14FBCB61AA016B3E43225A3546E2.
ENTROPY = bytes.fromhex("c876f4ae4c952efef2fa0f5419c09c43")
SALT = "someSalt".encode("ascii")  # Encoding.ASCII.GetBytes("someSalt")
ITERATIONS = 1000  # RegistryDarwin.KEY_ITERATIONS, set in .ctor
KEY_SIZE = 16  # DeriveBytes.GetBytes(16)
IV = bytes(16)  # GetEncryptionIV: 16 zero bytes

# Expected result for the first vector, produced by the game's own assembly.
FIXTURE_USER = "fixture-11"
FIXTURE_TOKEN = "EU-FICTIONAL-FIXTURE-ONLY-00000000"
FIXTURE_KEY = "06211705bcdbffaa3996eb36ac446bdc"
FIXTURE_CIPHERTEXT = (
    "4d3fe3f1d8c8347ba34988de4bfe06f8"
    "6fb0748cb4d24557297fc21e1d87755f"
    "f7719ce1bd8a2f55a5beb3aadd382a55"
)

EXTRA_VECTORS = [
    # Non-ASCII and longer than 16 UTF-16 units: exercises the low-byte cast and truncation.
    ("Józef-Łódź-fikcja-11", "US-FICTIONAL-SECOND-VECTOR-000000000001"),
    # Short non-ASCII name: the rest of ENTROPY stays untouched.
    ("zażółć", "EU-FICTIONAL-THIRD-VECTOR-0000000000000000000000"),
]


def mono_user_name(environ=None, uid=None):
    """Return what Environment.UserName gives under the game's Mono on Linux."""
    environ = os.environ if environ is None else environ
    if "USER" in environ:
        return environ["USER"]
    try:
        return pwd.getpwuid(os.getuid() if uid is None else uid).pw_name
    except KeyError:
        return "somebody"


def password_bytes(user_name):
    """ENTROPY XOR (byte)user_name[i] for i < min(16, len); string indices are UTF-16 code units."""
    units = user_name.encode("utf-16-le")
    password = bytearray(ENTROPY)
    for i in range(min(KEY_SIZE, len(units) // 2)):
        password[i] ^= units[2 * i]  # conv.u1 keeps the low byte of the char
    return bytes(password)


def derive_key(user_name):
    return hashlib.pbkdf2_hmac("sha1", password_bytes(user_name), SALT, ITERATIONS, KEY_SIZE)


def _aes_cbc(data, key, decrypt):
    try:
        from cryptography.hazmat.primitives import padding
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    except ImportError:
        command = ["openssl", "enc", "-aes-128-cbc", "-nosalt", "-K", key.hex(), "-iv", IV.hex()]
        if decrypt:
            command.append("-d")
        return subprocess.run(command, input=data, capture_output=True, check=True).stdout
    cipher = Cipher(algorithms.AES(key), modes.CBC(IV))
    if decrypt:
        unpadder = padding.PKCS7(128).unpadder()
        context = cipher.decryptor()
        return unpadder.update(context.update(data) + context.finalize()) + unpadder.finalize()
    padder = padding.PKCS7(128).padder()
    context = cipher.encryptor()
    padded = padder.update(data) + padder.finalize()
    return context.update(padded) + context.finalize()


def encrypt_token(token, user_name):
    """Bytes of <game dir>/token for this token and user name."""
    return _aes_cbc(token.encode("utf-8"), derive_key(user_name), decrypt=False)


def decrypt_token(data, user_name):
    return _aes_cbc(data, derive_key(user_name), decrypt=True).decode("utf-8")


def vector(user_name, token):
    key = derive_key(user_name)
    ciphertext = encrypt_token(token, user_name)
    if decrypt_token(ciphertext, user_name) != token:
        raise SystemExit(f"Round trip failed for {user_name!r}")
    return {
        "username": user_name,
        "username_utf16_units": len(user_name.encode("utf-16-le")) // 2,
        "password_hex": password_bytes(user_name).hex(),
        "salt_ascii": SALT.decode("ascii"),
        "iterations": ITERATIONS,
        "key_hex": key.hex(),
        "iv_hex": IV.hex(),
        "token": token,
        "ciphertext_hex": ciphertext.hex(),
        "size_bytes": len(ciphertext),
    }


def main():
    first = vector(FIXTURE_USER, FIXTURE_TOKEN)
    if first["key_hex"] != FIXTURE_KEY or first["ciphertext_hex"] != FIXTURE_CIPHERTEXT:
        raise SystemExit("Derivation differs from the reference game assembly")
    vectors = [first] + [vector(user, token) for user, token in EXTRA_VECTORS]
    print(json.dumps(vectors, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
