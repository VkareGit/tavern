// SPDX-License-Identifier: GPL-3.0-or-later
// Serving a synthetic build on the local test server (tests/net), apart
// from the rest of the library so that a program that only writes builds
// (tests/synthetictool) does not need the server.
#include "syntheticbuild.h"

#include "testserver.h"

namespace tavern::test {

void serveBuild(TestServer &server, const SyntheticBuild &build)
{
    for (auto it = build.whole.cbegin(); it != build.whole.cend(); ++it)
        server.route(it.key(), Script{.body = it.value()});
    for (auto it = build.archives.cbegin(); it != build.archives.cend(); ++it)
        server.route(it.key(), Script{.body = it.value()});
}

ContentTraffic contentTraffic(const TestServer &server, const SyntheticBuild &build, const QList<QByteArray> &paths)
{
    ContentTraffic traffic;
    for (const QByteArray &path : paths) {
        for (const Hit &hit : server.hits(path)) {
            ++traffic.requests;
            if (hit.range.startsWith("bytes=")) {
                const QList<QByteArray> parts = hit.range.mid(6).split('-');
                traffic.bytes += parts.at(1).toLongLong() - parts.at(0).toLongLong() + 1;
            } else {
                traffic.bytes += build.whole.value(path, build.archives.value(path)).size();
            }
        }
    }
    return traffic;
}

} // namespace tavern::test
