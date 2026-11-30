// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the xar reader (src/unity/xar.h).
//
// Every input is read two ways:
//
// 1. as a whole xar file: header, zlib TOC, TOC checksum in the heap;
// 2. unless it starts with "xar!", as the TOC's XML, both on its own and
//    wrapped by the harness into a valid container (right sizes, real zlib,
//    the right SHA-1 at heap offset 0), so mutated XML gets past every
//    checksum into the tree and path rules.
//
// A TOC that parses must keep what the reader promises: every parent comes
// before its child, every path is its parent's path, a slash and a name
// that is neither empty, "." nor ".."; a found Payload is a file with data.
// The XML read on its own and wrapped must agree when the wrapper's checksum
// fits. A broken promise traps like a crash does.
//
// Seeds: the head (header, TOC and TOC checksum) and the TOC of a package
// generated in the real one's shape, signature blocks included
// (tests/unity/testpackages.h, written by tests/unity/samples), and of
// Unity's recorded package when it is present (not part of the
// repository); tools/make_fuzz_seeds.py unity-xartoc collects them.

#include <QByteArray>
#include <QCryptographicHash>

#include <zlib.h>

#include <cstdint>
#include <cstdio>

#include "xar.h"

using namespace tavern;
using namespace tavern::unity;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_xartoc: check failed at line %d: %s\n", __LINE__, #condition);            \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

void checkToc(const XarToc &toc)
{
    for (std::size_t i = 0; i < toc.files.size(); ++i) {
        const XarFile &file = toc.files[i];
        CHECK(file.parent < int(i));
        const QString name = file.path.section(QLatin1Char('/'), -1);
        CHECK(!name.isEmpty() && name != u"." && name != u"..");
        if (file.parent < 0)
            CHECK(file.path == name);
        else
            CHECK(file.path == toc.files[std::size_t(file.parent)].path + QLatin1Char('/') + name);
    }
    const auto payload = findComponentPayload(toc);
    if (payload) {
        CHECK(payload->data.has_value());
        CHECK(payload->type == u"file");
        CHECK(payload->path.endsWith(QLatin1String("/Payload")));
    }
}

QByteArray wrap(QByteArrayView xml)
{
    uLongf length = compressBound(uLong(xml.size()));
    QByteArray toc(qsizetype(length), Qt::Uninitialized);
    if (compress2(reinterpret_cast<Bytef *>(toc.data()), &length, reinterpret_cast<const Bytef *>(xml.data()),
                  uLong(xml.size()), 6) != Z_OK)
        return {};
    toc.resize(qsizetype(length));
    QByteArray out("xar!");
    auto put = [&out](quint64 value, int bytes) {
        for (int i = bytes - 1; i >= 0; --i)
            out.append(char((value >> (8 * i)) & 0xff));
    };
    put(28, 2);
    put(1, 2);
    put(quint64(toc.size()), 8);
    put(quint64(xml.size()), 8);
    put(1, 4);
    out += toc;
    out += QCryptographicHash::hash(toc, QCryptographicHash::Sha1);
    return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView input(reinterpret_cast<const char *>(data), qsizetype(size));
    const auto archive = parseXarArchive(input);
    if (archive) {
        checkToc(archive->toc);
        CHECK(archive->heapOffset == quint64(archive->header.headerSize) + archive->header.tocCompressed);
    }
    if (input.startsWith("xar!") || input.isEmpty())
        return 0;
    const auto toc = parseXarToc(input);
    if (toc)
        checkToc(*toc);
    const QByteArray file = wrap(input);
    if (file.isEmpty())
        return 0;
    const auto wrapped = parseXarArchive(file);
    if (wrapped) {
        CHECK(toc.ok());
        CHECK(wrapped->toc.files.size() == toc->files.size());
    } else if (toc && toc->checksumStyle == u"sha1" && toc->checksumSize == 20 && toc->checksumOffset == 0) {
        // The wrapper put exactly that checksum there; only the limits on
        // the container (TOC sizes) may still refuse it.
        CHECK(wrapped.error().kind == ErrorKind::TooLarge);
    }
    return 0;
}
