#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write the token test vectors tests/game/tst_game checks against.

    python3 -I tests/game/make_token_vectors.py > tests/game/token-vectors.json

The vectors come from tools/token_vector.py, the independent implementation
of the token derivation (its vectors were reproduced byte for byte by the
game's own methods under its own Mono): first exactly the vectors its
main() prints, then user-name edge cases, computed with
the same script's vector() function. tests/game/run regenerates this output
and fails if the committed file differs. Every name and token is fictitious.
"""

import importlib.util
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("token_vector", ROOT / "tools" / "token_vector.py")
token_vector = importlib.util.module_from_spec(spec)
spec.loader.exec_module(token_vector)

# (case, user name, token). Each name is what Environment.UserName would be;
# the tokens vary in length around the AES block so padding is exercised.
EDGE_CASES = [
    # Empty USER: the password is s_entropy unchanged (card check 6).
    ("empty user name", "", "EU-FICTIONAL-EMPTY-USER-0000000"),
    # Mono's fallback when there is no USER and no passwd entry.
    ("fallback name", "somebody", "EU-FICTIONAL-FALLBACK-00000000"),
    # A character outside the BMP is two UTF-16 units (surrogates).
    ("non-BMP character", "fikcja-\U0001F600-x", "EU-FICTIONAL-EMOJI-0000000000"),
    # Exactly 16 UTF-16 units: every byte of the password is changed.
    ("exactly 16 units", "sixteen-units-xx", "EU-FICTIONAL-16"),
    # 17 units: the 17th must not count, so the key equals the 16-unit one.
    ("17 units", "sixteen-units-xxZ", "EU-FICTIONAL-16"),
    # Far past 16, with non-ASCII after the cut.
    ("longer than 16 with non-ASCII tail", "abcdefghijklmnopąęśćż", "EU-FICTIONAL-LONG-NAME"),
    # Non-ASCII low bytes: Ł is U+0141 (low byte 41), ó is U+00F3.
    ("non-ASCII low bytes", "Łó", "US-FICTIONAL-SHORT"),
    # A token of exactly one block gets a whole block of padding.
    ("16-byte token", "fixture-11", "EU-FICTIONAL-016"),
    ("15-byte token", "fixture-11", "EU-FICTIONAL-15"),
    ("1-byte token", "fixture-11", "E"),
    # "+" in the token is literal (percent-encoded as %2B in the callback).
    ("token with plus", "fixture-11", "EU-FICTIONAL+ONLY"),
]


def main():
    printed = [token_vector.vector(token_vector.FIXTURE_USER, token_vector.FIXTURE_TOKEN)]
    printed += [token_vector.vector(user, token) for user, token in token_vector.EXTRA_VECTORS]
    edge = []
    for case, user, token in EDGE_CASES:
        entry = token_vector.vector(user, token)
        entry["case"] = case
        edge.append(entry)
    json.dump({"printed_by_token_vector_py": printed, "edge_cases": edge}, sys.stdout, indent=2, ensure_ascii=False)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
