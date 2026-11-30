// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the cpio reader (src/unity/cpio.h) and, when the
// input starts with the gzip magic, the gzip decoder in front of it
// (src/unity/gzipstream.h), the chain the payload goes through.
//
// The first byte picks a piece size (1 to 64 bytes, or 0: all at once); the
// rest is fed once in pieces of that size and once whole. Both runs must end
// the same way (success, or an error of the same kind) and hand the sink the
// same entries with the same data: the readers are streaming, so where the
// input is cut must not matter. Every name the sink sees is normalised and
// safe, begin and end alternate, and each accepted entry gets exactly its
// declared number of bytes.
//
// Seeds: the head of a payload generated in the real one's shape (odd
// modes, links, long names) and an archive of the player files
// (tests/unity/testpackages.h, written by tests/unity/samples), the head of
// Unity's recorded payload when it is present (not part of the
// repository), each plain and gzipped; tools/make_fuzz_seeds.py unity-cpio
// writes them.

#include <QByteArray>
#include <QCryptographicHash>
#include <QList>

#include <cstdint>
#include <cstdio>

#include "cpio.h"
#include "gzipstream.h"

using namespace tavern;
using namespace tavern::unity;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_cpio: check failed at line %d: %s\n", __LINE__, #condition);              \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

struct Seen {
    QString name;
    quint32 mode;
    quint64 size;
    QByteArray digest;
};

class CheckingSink : public CpioSink {
public:
    QList<Seen> seen;
    bool open = false;
    quint64 got = 0;
    quint64 expected = 0;
    QCryptographicHash hash{QCryptographicHash::Sha1};

    Result<bool> begin(const CpioEntry &entry) override
    {
        CHECK(!open);
        CHECK(!entry.name.startsWith(u'/'));
        CHECK(!entry.name.startsWith(QLatin1String("./")));
        if (!entry.name.isEmpty())
            for (const QStringView part : QStringView(entry.name).split(u'/'))
                CHECK(!part.isEmpty() && part != u"." && part != u"..");
        got = 0;
        expected = entry.size;
        hash.reset();
        seen.append({entry.name, entry.mode, entry.size, {}});
        // Skip every third entry, so skipping is fuzzed too; a skipped entry
        // gets neither data nor end().
        open = seen.size() % 3 != 0;
        return open;
    }
    Status data(QByteArrayView piece) override
    {
        CHECK(open);
        got += quint64(piece.size());
        CHECK(got <= expected);
        hash.addData(piece);
        return {};
    }
    Status end() override
    {
        CHECK(open);
        CHECK(got == expected);
        open = false;
        seen.last().digest = hash.result();
        return {};
    }
};

struct Run {
    bool ok = false;
    ErrorKind kind = ErrorKind::Malformed;
    QString message;
    QList<Seen> seen;
};

Run run(QByteArrayView input, qsizetype step)
{
    GzipLimits gzipLimits;
    gzipLimits.maxOutput = 16u << 20;
    CpioLimits cpioLimits;
    cpioLimits.maxTotalData = 16u << 20;
    cpioLimits.maxEntries = 2000;
    CpioReader reader(cpioLimits);
    GzipDecoder gzip(gzipLimits);
    CheckingSink sink;
    const bool gzipped = input.startsWith("\x1f\x8b");
    const ByteSink toCpio = [&reader, &sink](QByteArrayView piece) { return reader.feed(piece, sink); };
    Status status;
    for (qsizetype at = 0; at < input.size() && status.ok(); at += step) {
        const QByteArrayView piece = input.sliced(at, std::min(step, input.size() - at));
        status = gzipped ? gzip.feed(piece, toCpio) : reader.feed(piece, sink);
    }
    if (status.ok() && gzipped)
        status = gzip.finish();
    if (status.ok())
        status = reader.finish();
    Run result;
    result.ok = status.ok();
    if (!status.ok()) {
        result.kind = status.error().kind;
        result.message = status.error().message;
    }
    result.seen = sink.seen;
    return result;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    if (size < 1)
        return 0;
    const QByteArrayView input(reinterpret_cast<const char *>(data + 1), qsizetype(size - 1));
    const qsizetype step = data[0] % 65 == 0 ? std::max<qsizetype>(1, input.size()) : qsizetype(data[0] % 65);
    const Run pieces = run(input, step);
    const Run whole = run(input, std::max<qsizetype>(1, input.size()));
    // FUZZ_CPIO_VERBOSE=1 with one input shows how both runs ended.
    if (qEnvironmentVariableIsSet("FUZZ_CPIO_VERBOSE"))
        std::fprintf(stderr, "pieces of %lld: %s\nwhole: %s\n", qint64(step),
                     pieces.ok ? "ok" : qPrintable(pieces.message), whole.ok ? "ok" : qPrintable(whole.message));
    CHECK(pieces.ok == whole.ok);
    if (!pieces.ok)
        CHECK(pieces.kind == whole.kind);
    // An error can stop the whole run earlier than the piecewise one, inside
    // the same entry at most; every entry both saw completely is the same.
    const qsizetype common = std::min(pieces.seen.size(), whole.seen.size());
    if (pieces.ok)
        CHECK(pieces.seen.size() == whole.seen.size());
    for (qsizetype i = 0; i < common; ++i) {
        CHECK(pieces.seen[i].name == whole.seen[i].name);
        CHECK(pieces.seen[i].mode == whole.seen[i].mode);
        CHECK(pieces.seen[i].size == whole.seen[i].size);
        if (!pieces.seen[i].digest.isEmpty() && !whole.seen[i].digest.isEmpty())
            CHECK(pieces.seen[i].digest == whole.seen[i].digest);
    }
    return 0;
}
