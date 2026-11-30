#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare version-controlled and non-ignored working files in two Git checkouts. See README.md."""
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from collections import Counter, defaultdict, deque

K, WINDOW, MIN_RUN = 20, 8, 48
INVENTORY_MARK = b"<!-- similarity " + b"inventory -->"  # split, so this file is not one
SOURCE = set("c cc cpp h hpp rs qml py sh bash js ts nix".split())
C_STYLE = set("c cc cpp h hpp rs qml js ts".split())
KEYWORDS = set("""
alignas as async auto await bool break case catch char class const constexpr continue
crate decltype default def do double dyn elif else enum except explicit extern false
final float fn for from if impl import in inline int is lambda let long loop match mod
move mut namespace new noexcept nullptr None null of operator override pass private
protected pub public raise ref register reinterpret_cast return self Self short signed
sizeof static static_cast struct super switch template this throw trait true try type
typedef typename union unsigned unsafe use using var virtual void volatile where while with
""".split())
WORD = re.compile(r"[^\W_]+", re.UNICODE)
LEX = (
    r'(?P<space>\s+)|(?P<comment>COMMENT)|'
    r'(?P<raw>(?:br|r)(?P<hash>\#{0,16})".*?"(?P=hash)|R"(?P<tag>[\w]{0,16})\(.*?\)(?P=tag)")|'
    r'(?P<string>"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\\n])*\')|'
    r'(?P<number>\b(?:0[xX][\da-fA-F_]+|0[bB][01_]+|[0-9][0-9_]*))|'
    r'(?P<id>[^\W\d]\w*)|(?P<op>::|->|==|!=|<=|>=|&&|\|\||<<|>>|.)'
)
LEXERS = {lang: re.compile(LEX.replace("COMMENT", comment), re.DOTALL)
          for lang, comment in (("c", r"//[^\n]*|/\*.*?(?:\*/|\Z)"), ("script", r"\#[^\n]*"))}


def git(root, *args):
    return subprocess.check_output(["git", "-C", str(root), *args])


def snapshot(root, rev, prefix=None):
    if not rev or rev.startswith("-"):
        raise ValueError("expected a Git revision")
    commit = git(root, "rev-parse", "--verify", rev + "^{commit}").decode().strip()
    args = ["ls-tree", "-rz", commit]
    if prefix is not None:
        args += ["--", prefix]
    entries = git(root, *args).split(b"\0")
    if not any(entries):
        raise ValueError(f"no files at {rev}:{prefix or '.'}")
    # Read all blobs in one batch, using Git's size-delimited binary format.
    metadata = []
    for entry in filter(None, entries):
        meta, name = entry.split(b"\t", 1)
        _, kind, oid = meta.split()
        if kind != b"blob":
            raise ValueError(f"nested checkout requires its own comparison: {name!r}")
        metadata.append((oid, os.fsdecode(name)))
    with subprocess.Popen(["git", "-C", str(root), "cat-file", "--batch"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as process:
        raw, _ = process.communicate(b"".join(oid + b"\n" for oid, _ in metadata))
        if process.returncode:
            raise ValueError(f"cannot read snapshot {commit}")
    pos = 0
    for oid, name in metadata:
        end = raw.index(b"\n", pos)
        found, kind, size = raw[pos:end].split()
        if found != oid or kind != b"blob":
            raise ValueError(f"missing blob: {name}")
        pos = end + 1 + int(size)
        label = name if prefix is None else commit[:12] + ":" + name
        yield label, raw[end + 1:pos]
        pos += 1


def files(root, revision, snapshots):
    if Path(os.fsdecode(git(root, "rev-parse", "--show-toplevel")).strip()).resolve() != root:
        raise ValueError(f"{root} must be a checkout root")
    if revision:
        yield from snapshot(root, revision)
    else:
        names = git(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--deduplicate")
        for name in filter(None, names.split(b"\0")):
            path = root / os.fsdecode(name)
            if not path.parent.resolve().is_relative_to(root):
                raise ValueError(f"parent directory outside checkout: {path}")
            if path.is_symlink():
                yield os.fsdecode(name), os.fsencode(os.readlink(path))
            elif path.is_file():
                yield os.fsdecode(name), path.read_bytes()
            elif path.exists():
                raise ValueError(f"nested checkout requires its own comparison: {path}")
    for spec in snapshots:
        rev, sep, prefix = spec.partition(":")
        if not sep or not prefix:
            raise ValueError("expected REV:PATH")
        yield from snapshot(root, rev, prefix)


def fingerprints(tokens):
    """Rightmost minimum in each window of stable hashes of consecutive tokens."""
    queue = deque()
    previous = -1
    for i in range(len(tokens) - K + 1):
        data = "\0".join(tokens[i:i + K]).encode()
        value = hashlib.blake2s(data, digest_size=8).digest()
        while queue and queue[-1][0] >= value:
            queue.pop()
        queue.append((value, i))
        if queue[0][1] <= i - WINDOW:
            queue.popleft()
        best, pos = queue[0]
        if i >= WINDOW - 1 and pos != previous:
            yield best, pos
            previous = pos


class Corpus:
    def __init__(self):
        self.items = defaultdict(set)
        self.sources = {}
        self.short_text = defaultdict(set)
        self.counts = Counter()

    def add(self, kind, key, path, line):
        self.items[kind, key].add((path, line))

    def phrase(self, value, path, line):
        words = list(WORD.finditer(value.casefold()))
        for i in range(len(words) - 8):
            group = words[i:i + 9]
            key = " ".join(w.group() for w in group)
            if len(key) >= 45:
                self.add("phrase", key, path, line + value.count("\n", 0, group[0].start()))

    def literal(self, value, path, line):
        key = " ".join(value.split()).casefold()
        if len(key) >= 24:
            self.add("literal", key, path, line)
        self.phrase(value, path, line)
        if key.isidentifier() and len(key.replace("_", "")) >= 20:
            self.add("name", key.replace("_", ""), path, line)
        if 32 <= len(key) <= 512 and len(key.split()) >= 4:
            self.short_text[key].add((path, line))

    def prose(self, content, path):
        # Join wrapped paragraphs, preserving the first line of each shingle.
        for m in re.finditer(r"(?m)^[^\n]+(?:\n[^\n]+)*", content):
            self.phrase(m.group(), path, 1 + content.count("\n", 0, m.start()))

    def code(self, path, content, lang, first=1):
        tokens, lines = [], []
        line = first
        leader = r"//[/!]?" if lang == "c" else r"\#"
        for group in re.finditer(r"(?m)(?:^[ \t]*" + leader + r"[^\n]*\n){2,}", content):
            self.phrase(group.group(), path, first + content.count("\n", 0, group.start()))
        for m in LEXERS[lang].finditer(content):
            value = m.group()
            start = line
            line += value.count("\n")
            if m.lastgroup == "space":
                continue
            if m.lastgroup == "comment":
                self.phrase(value, path, start)
                continue
            if m.lastgroup in {"string", "raw"}:
                literal = value[1:-1]
                if m.lastgroup == "raw":
                    if m["tag"] is not None:
                        literal = value[value.index("(") + 1:-(len(m["tag"]) + 2)]
                    else:
                        literal = value[value.index('"') + 1:-(len(m["hash"]) + 1)]
                self.literal(literal, path, start)
                value = "STR"
            elif m.lastgroup == "id":
                if value in KEYWORDS:
                    continue
                name = value.casefold().replace("_", "")
                if len(name) >= 20:
                    self.add("name", name, path, start)
                value = "ID"
            elif m.lastgroup == "number":
                digits = value.replace("_", "").lower()
                number = int(digits, 0 if digits.startswith(("0x", "0b")) else 10)
                value = str(number)
                if number >= 10000:
                    self.add("number", value, path, start)
            tokens.append(value)
            lines.append(start)
        # Preserve ordered byte data even when the two array declarations
        # have different types, brackets and numeric bases.
        for i, value in enumerate(tokens):
            if not value.isascii() or not value.isdecimal() or int(value) > 255:
                continue
            block = tokens[i:i + 15]
            if len(block) != 15 or block[1::2] != [","] * 7:
                continue
            values = block[::2]
            if all(v.isascii() and v.isdecimal() and int(v) <= 255 for v in values) and len(set(values)) >= 4:
                self.add("bytes", bytes(map(int, values)).hex(), path, lines[i])
        self.sources[path, first] = tokens, lines

    def index(self, path, data):
        self.counts["files"] += 1
        if data:
            self.add("file", hashlib.sha256(data).hexdigest(), path, 1)
        name = Path(path.split(":", 1)[-1])
        stem = re.sub(r"[\W_]", "", name.stem.casefold())
        if len(stem) >= 20:
            self.add("basename", stem, path, 1)
        # A report that quotes the other checkout marks itself (README.md) and
        # gets only the hash and filename checks above.
        if INVENTORY_MARK in data:
            return
        try:
            content = data.decode("utf-8-sig")
        except UnicodeDecodeError:
            return
        if "\0" in content:
            return
        self.counts["text"] += 1
        ext = name.suffix.lower().lstrip(".")
        if ext in SOURCE or content.startswith("#!"):
            self.code(path, content, "c" if ext in C_STYLE else "script")
            return
        # Non-source text includes markup, translations, fixtures and documents.
        # Quoted values are compared with source literals across file formats.
        if ext in {"md", "rst", "txt"} or name.name == "LICENSE":
            self.prose(content, path)
        for i, line in enumerate(content.splitlines(), 1):
            self.phrase(line, path, i)
            for value in re.findall(r'"((?:\\.|[^"\\])*)"|\x27([^\x27]*)\x27', line):
                self.literal(value[0] or value[1], path, i)
        # A data-driven generator can store complete C functions in TOML.
        if ext == "toml":
            for block in re.finditer(r"(?ms)^\s*(?:prelude|body)\s*=\s*'''(.*?)'''", content):
                self.code(path, block[1], "c", 1 + content.count("\n", 0, block.start(1)))


def token_hits(left, right):
    index = defaultdict(list)
    for key, (tokens, _) in right.sources.items():
        for mark, pos in fingerprints(tokens):
            index[mark].append((key, pos))
    found = defaultdict(lambda: (set(), set()))
    for (path, _), (a, lines) in left.sources.items():
        covered = {}
        for mark, i in fingerprints(a):
            for key, j in index.get(mark, ()):
                diagonal = key, j - i
                if covered.get(diagonal, -1) >= i + K:
                    continue
                b, other_lines = right.sources[key]
                if a[i:i + K] != b[j:j + K]:
                    continue
                lo, hi = i, i + K
                while lo and j + lo > i and a[lo - 1] == b[j + lo - i - 1]:
                    lo -= 1
                while hi < len(a) and j + hi - i < len(b) and a[hi] == b[j + hi - i]:
                    hi += 1
                covered[diagonal] = hi
                run = a[lo:hi]
                if len(run) < MIN_RUN or len(set(run)) < 8:
                    continue
                places = found["tokens", " ".join(run)]
                places[0].add((path, lines[lo]))
                places[1].add((key[0], other_lines[j + lo - i]))
    return found


def near_literals(left, right):
    # Restrict candidates by an adjacent pair of words, then check character
    # similarity in both directions (SequenceMatcher can be order-sensitive).
    def pairs(value):
        words = WORD.findall(value)
        return set(zip(words, words[1:]))

    index = defaultdict(set)
    for value in right.short_text:
        for pair in pairs(value):
            index[pair].add(value)
    hits = {}
    for a, places in left.short_text.items():
        candidates = set()
        for pair in pairs(a):
            candidates.update(index.get(pair, ()))
        for b in candidates:
            if a == b or 2 * min(len(a), len(b)) < 0.90 * (len(a) + len(b)):
                continue
            first = difflib.SequenceMatcher(None, a, b, autojunk=False)
            if first.quick_ratio() < 0.90 or first.ratio() < 0.90:
                continue
            if difflib.SequenceMatcher(None, b, a, autojunk=False).ratio() >= 0.90:
                key = json.dumps(sorted((a, b)), ensure_ascii=False)
                left_places, right_places = hits.setdefault(("near", key), (set(), set()))
                left_places.update(places)
                right_places.update(right.short_text[b])
    return hits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path)
    for side in ("left", "right"):
        parser.add_argument("--" + side + "-rev", metavar="REV", help="scan a pinned tree in place of working files")
        parser.add_argument("--" + side + "-history", metavar="REV:PATH", action="append", default=[])
    parser.add_argument("--json", action="store_true", help="emit a complete machine-readable inventory")
    args = parser.parse_args()
    corpora = []
    for root, revision, history in ((args.left, args.left_rev, args.left_history),
                                    (args.right, args.right_rev, args.right_history)):
        corpus = Corpus()
        for path, data in files(root.resolve(), revision, history):
            corpus.index(path, data)
        if not corpus.counts["files"]:
            raise ValueError(f"no tracked files: {root}")
        corpora.append(corpus)
    left, right = corpora
    hits = token_hits(left, right)
    hits.update(near_literals(left, right))
    for item in left.items.keys() & right.items.keys():
        hits[item] = left.items[item], right.items[item]
    priority = ["file", "tokens", "bytes", "phrase", "near", "literal", "name", "basename", "number"]
    rows = []
    for kind, key in sorted(hits, key=lambda item: (priority.index(item[0]), -len(item[1]), item[1])):
        a, b = hits[kind, key]
        rows.append(dict(kind=kind, value=key, left=sorted(a), right=sorted(b)))
    summary = dict(left=left.counts, right=right.counts, groups=len(rows),
                   by_kind=Counter(row["kind"] for row in rows))
    if args.json:
        print(json.dumps(dict(summary=summary, hits=rows), ensure_ascii=False))
    else:
        for i, row in enumerate(rows, 1):
            print(f'{i}. {row["kind"]} {json.dumps(row["value"], ensure_ascii=False)}')
            for side in ("left", "right"):
                print("  " + side + " " + ", ".join(f"{p}:{n}" for p, n in row[side]))
        print(json.dumps(summary, sort_keys=True))
    return int(bool(rows))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Scan failed: {error}", file=sys.stderr)
        sys.exit(2)
