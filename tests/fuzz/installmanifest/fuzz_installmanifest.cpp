// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the install manifest parser and its tag filter
// (src/engine/installmanifest.h).
//
// The format has no checksum and no slack: every byte of a manifest is a
// field. So a manifest that parses must write back to exactly the input:
// the harness serializes what the parser returned (header, tags, entries)
// and compares it byte for byte. That catches a lost or invented byte, a
// path decoded into something else (a dropped byte-order mark, a
// replacement character), a mask of the wrong length, or data accepted after
// the last entry. The tag filter is checked against a plain loop over the
// masks for the first tags of the manifest, and a select that names a
// missing or doubled tag must fail with that kind.
//
// The seeds are small manifests cut from the BLTE-decoded install manifests
// of the synthetic builds and of any recording, with every tag of the
// original (tools/make_fuzz_seeds.py; bin/fuzz writes them). By hand:
//   build/check/fuzz/tests/fuzz/installmanifest/fuzz_installmanifest -max_total_time=60 \
//       build/fuzz-corpus/installmanifest build/check/fuzz-seeds/installmanifest

#include <QByteArray>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <cstdio>

#include "installlayout.h"
#include "installmanifest.h"

using namespace tavern;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_installmanifest: check failed at line %d: %s\n", __LINE__, #condition);   \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

void appendBe(QByteArray &out, quint64 value, int width)
{
    for (int shift = 8 * (width - 1); shift >= 0; shift -= 8)
        out.append(static_cast<char>((value >> shift) & 0xff));
}

QByteArray serialize(const InstallManifest &manifest)
{
    QByteArray out("IN\x01\x10", 4);
    appendBe(out, quint64(manifest.tags().size()), 2);
    appendBe(out, quint64(manifest.entries().size()), 4);
    for (const InstallTag &tag : manifest.tags()) {
        out += tag.name.toUtf8();
        out.append('\0');
        appendBe(out, tag.type, 2);
        out += tag.mask;
    }
    for (const InstallEntry &entry : manifest.entries()) {
        out += entry.path.toUtf8();
        out.append('\0');
        out.append(reinterpret_cast<const char *>(entry.contentKey.data()), qsizetype(entry.contentKey.size()));
        appendBe(out, entry.size, 4);
    }
    return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArray input(reinterpret_cast<const char *>(data), qsizetype(size));
    const auto manifest = parseInstallManifest(input);
    if (!manifest)
        return 0;

    CHECK(serialize(*manifest) == input);
    const qsizetype entries = manifest->entries().size();
    for (const InstallTag &tag : manifest->tags())
        CHECK(tag.mask.size() == (entries + 7) / 8);

    // Every path of the manifest goes through the layout rules before it
    // names a file on disk (src/engine/installlayout.h): one that is not a
    // safe relative path is refused, and one that maps somewhere maps to a
    // safe relative path.
    for (const InstallEntry &entry : manifest->entries()) {
        const auto target = installTarget(entry.path);
        if (!isSafeRelativePath(entry.path))
            CHECK(!target);
        if (target && !target->dropped())
            CHECK(isSafeRelativePath(target->path));
    }

    // The filter for the first one, two and three tags, against a plain
    // loop; names given twice must be refused instead.
    QStringList names;
    for (qsizetype n = 0; n < std::min<qsizetype>(3, manifest->tags().size()); ++n) {
        names.append(manifest->tags().at(n).name);
        qsizetype sameName = 0;
        for (const InstallTag &tag : manifest->tags())
            sameName += tag.name == names.last();
        const auto selected = manifest->select(names);
        if (sameName > 1) {
            CHECK(!selected && selected.error().kind == ErrorKind::Ambiguous);
            return 0;
        }
        CHECK(selected.ok());
        QList<qsizetype> expected;
        for (qsizetype i = 0; i < entries; ++i) {
            bool all = true;
            for (qsizetype t = 0; t <= n; ++t)
                all = all && manifest->tags().at(t).covers(i);
            if (all)
                expected.append(i);
        }
        CHECK(*selected == expected);
    }
    const auto missing = manifest->select({QStringLiteral("no such tag \x01")});
    CHECK(!missing && missing.error().kind == ErrorKind::NotFound);
    return 0;
}
