// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the text formats: the patch-service tables
// (src/engine/bpsv.h, versionservice.h), the config files (tactconfig.h)
// and the CDN URL builder (cdnurl.h).
//
// Every input goes through every parser, so a table mutated into something
// config-like (or the other way round) is still exercised. Besides "no crash,
// no sanitizer report", the harness checks what must hold for any input:
//
// - a region lookup that succeeds returns that region, with hosts and paths
//   that the URL builder accepts and turns into an http:// URL;
// - a config always passes the name check against its own MD5, and reading
//   it with that name gives the same answer as parsing it directly;
// - keys survive a round trip through hex.
//
// The seeds are the four text responses of the synthetic builds and of any
// recording (tools/make_fuzz_seeds.py; bin/fuzz writes them). Run by
// bin/check; by hand:
//   build/check/fuzz/tests/fuzz/textparsers/fuzz_textparsers -max_total_time=60 build/fuzz-corpus/textparsers build/check/fuzz-seeds/textparsers

#include <QByteArrayView>
#include <QString>

#include <cstdint>
#include <cstdio>

#include "bpsv.h"
#include "cdnurl.h"
#include "md5.h"
#include "tactconfig.h"
#include "versionservice.h"

using namespace tavern;

namespace {

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "fuzz_textparsers: check failed at line %d: %s\n", __LINE__, #condition);       \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)

void checkKey(const Md5 &key)
{
    const QString hex = toHex(key);
    CHECK(hex.size() == 32);
    const auto back = md5FromHex(hex);
    CHECK(back && *back == key);
}

void tables(QByteArrayView input)
{
    const auto table = parseBpsv(input);
    if (!table)
        return;
    for (const QStringList &row : table->rows)
        CHECK(row.size() == table->columns.size());
    // Look up the recorded region and the first cell of every row, so a
    // mutated table also reaches the success paths, not only "not found".
    QStringList regions{QStringLiteral("eu")};
    for (qsizetype i = 0; i < table->rows.size() && i < 4; ++i) {
        if (!table->columns.isEmpty())
            regions.append(table->rows.at(i).first());
    }
    for (const QString &region : regions) {
        if (const auto version = findVersion(*table, region)) {
            CHECK(version->region == region);
            checkKey(version->buildConfig);
            checkKey(version->cdnConfig);
        }
        if (const auto cdn = findCdn(*table, region)) {
            CHECK(cdn->name == region);
            CHECK(!cdn->hosts.isEmpty());
            const Md5 key{};
            for (const QString &host : cdn->hosts) {
                const auto url = archiveIndexUrl(host, cdn->path, key);
                CHECK(url.ok());
                CHECK(url->startsWith(QLatin1String("http://") + host + QLatin1Char('/') + cdn->path + QLatin1String("/data/00/00/")));
            }
        }
    }
}

void configs(QByteArrayView input)
{
    const Md5 name = md5Of(input);
    CHECK(verifyConfigName(input, name).ok());

    const auto build = parseBuildConfig(input);
    const auto readBuild = readBuildConfig(input, name);
    CHECK(build.ok() == readBuild.ok());
    if (build) {
        checkKey(build->encoding.contentKey);
        checkKey(build->encoding.encodingKey);
        CHECK(!build->installEncodedSize || build->installEncodingKey);
    }

    const auto cdn = parseCdnConfig(input);
    const auto readCdn = readCdnConfig(input, name);
    CHECK(cdn.ok() == readCdn.ok());
    if (cdn) {
        for (const Md5 &archive : cdn->archives)
            checkKey(archive);
    }

    if (const auto config = parseConfig(input)) {
        // Every field the parser reports is either readable or a duplicate.
        const auto encoding = config->values(u"encoding");
        CHECK(encoding.ok() || encoding.error().kind == ErrorKind::NotFound || encoding.error().kind == ErrorKind::Ambiguous);
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView input(reinterpret_cast<const char *>(data), qsizetype(size));
    tables(input);
    configs(input);
    return 0;
}
