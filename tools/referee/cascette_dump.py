# SPDX-License-Identifier: GPL-3.0-or-later
"""Project the unmodified upstream parsers' results onto the comparison fields."""
import hashlib
import json
import logging
import sys
from pathlib import Path

import structlog
from cascette_tools.formats.blte import decompress_blte
from cascette_tools.formats.cdn_archive import CdnArchiveParser
from cascette_tools.formats.config import BuildConfigParser, CDNConfigParser
from cascette_tools.formats.encoding import EncodingParser
from cascette_tools.formats.install import InstallParser

structlog.configure(wrapper_class=structlog.make_filtering_bound_logger(logging.WARNING))


def write_rows(path, rows):
    with path.open("w", encoding="utf-8", newline="\n") as out:
        for row in rows:
            print(*row, sep="\t", file=out)


def config_rows(config, names):
    for name in names.split():
        values = getattr(config, name.replace("-", "_"))
        if isinstance(values, str):
            values = values.split()
        yield (name, *values)


def dump(fixtures, output):
    for item in json.loads((fixtures / "index.json").read_bytes())["files"]:
        path = fixtures / item["file"]
        kind = path.suffix
        if kind == ".buildconfig":
            config = BuildConfigParser().parse(path.read_bytes())
            write_rows(output / "buildconfig", config_rows(config,
                       "encoding encoding-size install install-size root build-name build-product build-uid"))
        elif kind == ".cdnconfig":
            config = CDNConfigParser().parse(path.read_bytes())
            write_rows(output / "cdnconfig", config_rows(config,
                       "archives archives-index-size archive-group file-index file-index-size "
                       "patch-archives patch-archives-index-size patch-archive-group patch-file-index patch-file-index-size"))
        elif kind == ".index":
            index = CdnArchiveParser().parse(path.read_bytes())
            write_rows(output / path.name, ((e.encoding_key.hex(), e.offset, e.size) for e in index.entries))
        elif kind in (".encoding", ".install", ".range", ".loose"):
            content = decompress_blte(path.read_bytes())
            (output / (path.name + ".decoded")).write_bytes(content)
            if kind == ".encoding":
                parser = EncodingParser()
                table = parser.parse(content)
                pages = (parser.load_ckey_page_sequential(content, table, i)
                         for i in range(table.header.ckey_page_count))
                write_rows(output / "pairs", ((entry.content_key.hex(), key.hex())
                           for page in pages for entry in page.entries for key in entry.encoding_keys))
            elif kind == ".install":
                manifest = InstallParser().parse(content)
                write_rows(output / "tags", ((i, tag.name, tag.tag_type, hashlib.sha256(tag.bit_mask).hexdigest())
                           for i, tag in enumerate(manifest.tags)))
                required = {"OSX", "enUS", "Production"}
                write_rows(output / "selected", ((e.filename, e.md5_hash.hex(), e.size)
                           for e in manifest.entries if required.issubset(e.tags)))


if __name__ == "__main__":
    dump(Path(sys.argv[1]), Path(sys.argv[2]))
