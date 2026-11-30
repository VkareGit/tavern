<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Checkout similarity scan

Compares Tavern with the checkout of another program; it was used to show
that Tavern shares no code with an earlier launcher it was measured against.
From Tavern, run with Python 3.9+ and Git, naming the other checkout (and,
if parts of it exist only in its history, those revisions and paths):

```sh
python3 tools/similarity/scan.py . OTHER_CHECKOUT [--right-history REV:PATH ...]
```

By default the scanner compares tracked working files and non-ignored untracked files. Use stationary checkouts, or pin either tree with `--left-rev REV` and `--right-rev REV`. Additional `--left-history REV:PATH` and `--right-history REV:PATH` options are repeatable. Use `--json` for machine-readable output.

Exit **0** means no candidates, **1** means matches need review, and **2** means the comparison failed. All matches count, including known protocol fields and standard licence wording.

| Evidence | Threshold |
| --- | --- |
| Files | Identical SHA-256 for any non-empty file, including binary assets. Symlinks are compared by link text. |
| Wording | Case-folded, whitespace-normalized literals of 24+ characters, or nine consecutive words totaling 45+ characters. Strings of 32–512 characters with four or more whitespace-separated words and a shared adjacent word pair also qualify at 90% character similarity in both directions. |
| Names and constants | Identifiers or filename stems of 20+ normalized characters, integers of 10,000+, or eight comma-separated bytes with four distinct values. |
| Code | Strip comments, whitespace and common keywords, map identifiers and strings to placeholders, retain operators and integers. Winnow 20-token shingles with a window of eight. Extend and verify each seed in both directions. Report runs of 48+ tokens with eight distinct values. |

Groups are ranked by evidence type, then normalized key length. Each lists all starting locations on both sides. Line 1 denotes a whole file or filename. A file holding an HTML comment whose text is `similarity inventory` (a report that quotes the other checkout) receives only the hash and filename checks, so it does not match its own quotations.

The lexical rules cover C/C++, Rust, QML, scripts and multiline C bodies in the stand-in table. Other UTF-8 text receives a wording scan. Reordered logic, heavily paraphrased prose and edited binary assets need manual examination.
