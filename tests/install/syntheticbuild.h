// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Small synthetic builds of a fake game, served by the local test server
// exactly as Blizzard's patch service and CDN serve a real one: the versions
// and cdns tables, both configs, the encoding table and the install manifest
// as BLTE objects, archive indexes, archives answered by byte range, and
// loose objects. Written from the layouts of https://wowdev.wiki/TACT and
// https://wowdev.wiki/BLTE (the formats the engine's parsers read), not from the parsers, so a parser bug
// does not hide behind a matching generator bug; the recorded build's own
// tests cover the real bytes.
//
// A later build is made from an earlier one the way Blizzard publishes an
// update: content that is unchanged keeps its encoding key and its place in
// the earlier archive, new content goes into a new archive (or stays
// loose), and the CDN config lists every archive. So an update can be
// measured: the requests and bytes for content are exactly the new objects.

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>

#include <optional>

#include "md5.h"
#include "testserver.h"

namespace tavern::test {

struct SyntheticFile {
    // The path in the install manifest (before the mapping of src/engine/installlayout.h).
    QByteArray path;
    QByteArray content;
    // Default: OSX, enUS, Production.
    QList<QByteArray> tags{"OSX", "enUS", "Production"};
    // Not put in an archive: fetched under its own encoding key.
    bool loose = false;
};

struct SyntheticObject {
    Md5 contentKey{};
    Md5 encodingKey{};
    quint64 contentSize = 0;
    quint64 encodedSize = 0;
    // The URL path it is fetched from, and its place there (offset 0 and
    // the whole body for a loose object).
    QByteArray path;
    quint64 offset = 0;
    bool loose = false;
    QByteArray encoded;
};

struct SyntheticBuild {
    QString versionsName;
    quint32 buildId = 0;
    Md5 buildConfig{};
    Md5 cdnConfig{};
    // URL path -> body, for everything served whole (tables, configs, the
    // two BLTE manifests, indexes, loose objects).
    QHash<QByteArray, QByteArray> whole;
    // URL path -> body, for archives (served with byte ranges).
    QHash<QByteArray, QByteArray> archives;
    // Content key (hex) -> where it is.
    QHash<QString, SyntheticObject> objects;
    QList<SyntheticFile> files;
    // The loose-object index the CDN config names (`file-index`), listing
    // every loose object of the build; nullopt when it has none or the
    // build was made without one.
    std::optional<Md5> fileIndex;

    // Every object of `files` whose content key is not in `earlier`.
    QList<SyntheticObject> newObjects(const SyntheticBuild &earlier) const;
};

inline constexpr char syntheticCdnPath[] = "tpr/hs";

// `earlier`: the build this one updates (its archives stay listed and
// unchanged content keeps its place). `withFileIndex`: the CDN config names
// a loose-object index of the build's loose objects (as Blizzard's CDN
// configs do) when there is at least one.
SyntheticBuild makeBuild(const QList<SyntheticFile> &files, const QString &versionsName, quint32 buildId,
                         const SyntheticBuild *earlier = nullptr, bool withFileIndex = true);

// A loose-object index (fileindex.h) of `objects`: 4 KiB blocks of 20-byte
// entries (key, 4-byte big-endian size, no offset field), the TOC and the
// footer with a zero offset width; `name` is set to the MD5 of the footer.
QByteArray looseObjectIndex(QList<SyntheticObject> objects, Md5 &name);

// Routes every path of `build` (replacing the tables an earlier build had).
void serveBuild(TestServer &server, const SyntheticBuild &build);

// A BLTE object of `content`: chunks of `chunkSize`, every other one zlib.
QByteArray blteOf(const QByteArray &content, qsizetype chunkSize = 4096);
// Its encoding key: the MD5 of the BLTE header.
Md5 blteKey(const QByteArray &encoded);

// Bytes served for content (archive ranges and loose objects) according to
// the server's log, counting only requests from `fromHit` on.
struct ContentTraffic {
    int requests = 0;
    qint64 bytes = 0;
};
ContentTraffic contentTraffic(const TestServer &server, const SyntheticBuild &build, const QList<QByteArray> &paths);

// An icns file holding an "ic08" element with `png` and one other element.
QByteArray icnsWith(const QByteArray &png);

// A native function a managed assembly imports through [DllImport].
struct SyntheticImport {
    QByteArray module;
    QByteArray entryPoint;
};

// A minimal .NET assembly (a PE32 DLL with a CLI header and metadata) whose
// only content is one type with one P/Invoke method per import, so the
// launch area's import reader and the stand-in installer's coverage check
// see a game that imports exactly `imports`. Written from ECMA-335, 6th
// edition, partition II: 25 (the PE file), 24.2 (the metadata root, the #~
// stream and the #Strings heap) and 22 (Module, TypeDef, MethodDef,
// ModuleRef and ImplMap rows), not from the reader. `padding` bytes of
// filler after the metadata make different files of the same imports.
QByteArray managedAssembly(const QList<SyntheticImport> &imports, int padding = 0);

// The stand-ins bin/build made next to the program under test
// (<build root>/stubs), or $TAVERN_STUBS_DIR; empty when neither exists.
QString builtStandIns();
// One import the built stand-ins cover: the first module and the first
// function of the first library in their manifest.
std::optional<SyntheticImport> coveredImport(const QString &standInsDir);

} // namespace tavern::test
