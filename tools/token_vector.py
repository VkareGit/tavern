#!/usr/bin/env python3
"""Print the fixed, offline Hearthstone storage test vector. Requires OpenSSL."""

import json
import subprocess

USERNAME = "fixture-11"
TOKEN = "EU-FICTIONAL-FIXTURE-ONLY-00000000"
# Captured from the reference assembly inside a sandbox with a fictitious user.
FIXTURE_KEY = "06211705bcdbffaa3996eb36ac446bdc"
FIXTURE_IV = "00000000000000000000000000000000"
REFERENCE_CIPHERTEXT = (
    "4d3fe3f1d8c8347ba34988de4bfe06f8"
    "6fb0748cb4d24557297fc21e1d87755f"
    "f7719ce1bd8a2f55a5beb3aadd382a55"
)


def main():
    encrypted = subprocess.run(
        ["openssl", "enc", "-aes-128-cbc", "-nosalt", "-K", FIXTURE_KEY, "-iv", FIXTURE_IV],
        input=TOKEN.encode("utf-8"),
        capture_output=True,
        check=True,
    ).stdout
    if encrypted.hex() != REFERENCE_CIPHERTEXT:
        raise SystemExit("Ciphertext differs from the reference game assembly")
    print(json.dumps({
        "username": USERNAME,
        "token": TOKEN,
        "key_hex": FIXTURE_KEY,
        "iv_hex": FIXTURE_IV,
        "ciphertext_hex": encrypted.hex(),
        "size_bytes": len(encrypted),
    }, indent=2))


if __name__ == "__main__":
    main()
