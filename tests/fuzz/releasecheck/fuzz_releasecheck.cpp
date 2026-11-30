// SPDX-License-Identifier: GPL-3.0-or-later
// libFuzzer harness for the release check's readers (src/releasecheck):
// the answer of the latest Tavern release, which comes from the network,
// and the check's record in the state directory, which anyone who can
// write there can change.
//
// Promises checked besides "no crash, no sanitizer report":
//
//  - an answer that names a version offers exactly that version, and its
//    page is always the one built under the project's address for it
//    (https, the project's host and path, /releases/tag/vX.Y.Z), whatever
//    the answer's html_url says;
//  - an accepted version reads back as the text it was read from;
//  - an accepted record writes and reads back as itself;
//  - an accepted project address is https and reads back as the text.
//
// Seeds: tools/make_fuzz_seeds.py release_check_seeds (answers shaped like
// the example in GitHub's REST API documentation, hostile pages, a record).

#include <cstdint>

#include "../check.h"
#include "checkrecord.h"
#include "tavernrelease.h"

using namespace tavern;
using namespace tavern::releasecheck;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const QByteArrayView bytes(reinterpret_cast<const char *>(data), qsizetype(size));
    static const ProjectAddress project = *parseProjectAddress(QStringLiteral("https://github.com/VkareGit/tavern"));

    const auto latest = parseLatestRelease(bytes, project);
    if (latest && latest->version) {
        FUZZ_CHECK(latest->notOffered.isEmpty());
        FUZZ_CHECK(latest->page == releasePage(project, *latest->version));
        FUZZ_CHECK(latest->page.scheme() == QStringLiteral("https"));
        FUZZ_CHECK(latest->page.host() == QStringLiteral("github.com"));
        FUZZ_CHECK(latest->page.path() == QStringLiteral("/VkareGit/tavern/releases/tag/") + latest->version->tag());
        FUZZ_CHECK(parseVersion(latest->version->text()) == latest->version);
    } else if (latest) {
        FUZZ_CHECK(!latest->notOffered.isEmpty() && latest->page.isEmpty() && !latest->pageConfirmed);
    }

    const auto record = parseCheckRecord(bytes);
    if (record) {
        const auto again = parseCheckRecord(serializeCheckRecord(*record));
        FUZZ_CHECK(again.ok());
        FUZZ_CHECK(*again == *record);
    }

    const QString text = QString::fromUtf8(bytes.left(64));
    if (const auto version = parseVersion(text))
        FUZZ_CHECK(version->text() == text);
    if (const auto tagged = parseTag(text))
        FUZZ_CHECK(tagged->tag() == text);
    if (const auto address = parseProjectAddress(text)) {
        FUZZ_CHECK(address->page.scheme() == QStringLiteral("https"));
        FUZZ_CHECK(address->page.toString(QUrl::FullyEncoded) == text);
    }
    return 0;
}
