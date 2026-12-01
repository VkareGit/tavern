// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Synthetic builds of a fake game, served by the local test server exactly
// as Blizzard's patch service and CDN serve a real one: the versions and
// cdns tables, both configs, the encoding table and the install manifest as
// BLTE objects, archive indexes, archives answered by byte range, loose
// objects and the loose-object index. Written from the layouts of
// https://wowdev.wiki/TACT and https://wowdev.wiki/BLTE (the formats the
// engine's parsers read), not from the parsers, so a parser bug does not
// hide behind a matching generator bug. tools/verify_fixture_formats.py, a
// separate reader in Python, checks what this library writes
// (tests/generator), and tools/referee compares the engine with a third
// implementation on it.
//
// A later build is made from an earlier one the way Blizzard publishes an
// update: content that is unchanged keeps its encoding key and its place in
// the earlier archive, new content goes into a new archive (or stays
// loose), and the CDN config lists every archive. So an update can be
// measured: the requests and bytes for content are exactly the new objects.
//
// Two kinds of build come out of makeBuild: the small ones the installer's
// tests write by hand (a few files, one archive, the default layout), and
// the standard build of syntheticgame.h, which uses every option of
// SyntheticLayout to look like the recorded build: many tags, several
// archives, ESpecs with mixed chunk modes, every config field.

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMap>
#include <QString>

#include <optional>

#include "md5.h"

namespace tavern::test {

// The local test server of tests/net; a program that serves a build
// compiles it in.
class TestServer;

struct SyntheticFile {
    // The path in the install manifest (before the mapping of src/engine/installlayout.h).
    QByteArray path;
    QByteArray content;
    // Default: OSX, enUS, Production.
    QList<QByteArray> tags{"OSX", "enUS", "Production"};
    // Not put in an archive: fetched under its own encoding key.
    bool loose = false;
    // How the object is encoded (blteencoder.h). Empty: chunks of 4 KiB,
    // stored and zlib in turn (blteOf).
    QByteArray espec{};
};

struct SyntheticTag {
    QByteArray name;
    // The tag's type: 1 platform, 2 region, 3 locale, 4 texture format,
    // 5 category, 6 content set, 7 store, 8 channel (as in the recorded
    // build's manifest).
    quint16 type = 0;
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
    QByteArray espec;
    // Its chunk modes, "NZN".
    QString modes;
};

// What an archive index or loose-object index holds, as written.
struct SyntheticIndexFacts {
    qsizetype bytes = 0;
    qsizetype blocks = 0;
    qsizetype entries = 0;
    QByteArray tocChecksum;     // hex, 8 bytes
    QByteArray footerChecksum;  // hex, 8 bytes
    // Lowest and highest key, with size and offset.
    Md5 firstKey{}, lastKey{};
    quint64 firstSize = 0, firstOffset = 0, lastSize = 0, lastOffset = 0;
    // Every key it lists.
    QList<Md5> keys;
};

// The numbers of a build, kept while it is written (not read back from its
// bytes), for the expected.json beside a recording (recording.h).
struct SyntheticFacts {
    QByteArray versionsTable, cdnsTable;
    qsizetype versionsRows = 0, cdnsRows = 0;
    quint64 versionsSeqn = 0, cdnsSeqn = 0;
    // The hosts of every row of the cdns table, by its name.
    QMap<QByteArray, QList<QByteArray>> cdnHosts;
    QByteArray cdnConfigPath;
    qsizetype buildConfigFields = 0, cdnConfigFields = 0;
    QList<QByteArray> archiveGroup, patchArchives;
    QList<QByteArray> buildUid;
    // The encoding table.
    qsizetype encodingBytes = 0;
    QString encodingModes;
    quint32 contentPages = 0, encodedPages = 0;
    qsizetype especBlockBytes = 0;
    QList<QByteArray> especs;
    QByteArray tableEspec;
    qsizetype contentKeys = 0, encodedKeys = 0;
    Md5 contentKeyMin{}, contentKeyMax{}, encodedKeyMin{}, encodedKeyMax{};
    // The install manifest.
    qsizetype installBytes = 0;
    QString installModes;
    QByteArray installEspec;
    qsizetype entriesStart = 0;
    // Archive name (hex) -> its index.
    QMap<QByteArray, SyntheticIndexFacts> indexes;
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
    // The tags of the install manifest, in its order.
    QList<SyntheticTag> tags;
    // Every archive the CDN config lists, in its order.
    QList<Md5> archiveList;
    // The loose-object index the CDN config names (`file-index`), listing
    // every loose object of the build; nullopt when it has none or the
    // build was made without one.
    std::optional<Md5> fileIndex;
    // The two BLTE manifests and their keys.
    Md5 encodingContentKey{}, encodingKey{}, installContentKey{}, installKey{};
    // The first host of the first row of the cdns table.
    QByteArray cdnHost;
    SyntheticFacts facts;

    // Every object of `files` whose content key is not in `earlier`.
    QList<SyntheticObject> newObjects(const SyntheticBuild &earlier) const;
};

inline constexpr char syntheticCdnPath[] = "tpr/hs";

// Everything a build has beyond its files. The defaults are the small
// builds of the installer's tests.
struct SyntheticLayout {
    // Every tag of the install manifest. Empty: OSX and Windows
    // (platform), EU (region), enUS and deDE (locale), Production
    // (channel).
    QList<SyntheticTag> tags{};
    // The CDN config names a loose-object index of the build's loose
    // objects (as Blizzard's CDN configs do) when there is at least one.
    bool withFileIndex = true;
    // At most this many members per new archive; 0: one archive.
    int archiveMembers = 0;
    // An archive of an earlier build that this build still lists although
    // none of its files uses it, with this many members (0: none).
    int unusedArchiveMembers = 0;
    // Filler between archive members: 7 bytes, or 1 to 61 bytes that
    // change from member to member.
    bool varyFiller = false;
    // The rows of the versions table (one more, of another build, when
    // otherBuildRegion is set) and of the cdns table.
    QList<QByteArray> versionsRegions{"eu", "us"};
    QByteArray otherBuildRegion{};
    QList<QByteArray> cdnsRegions{"eu", "us"};
    // The hosts every cdns row names (one region gets a third when there
    // are two or more, as a real table has rows of different length).
    QList<QByteArray> cdnHosts{"cdn.invalid"};
    // The config fields Tavern does not read (download and size
    // manifests, patch archives, archive groups, build token), with
    // made-up keys of files the build does not serve.
    bool fullConfigs = false;
    // Sequence numbers of the two tables (0: the build id and 1).
    quint64 versionsSeqn = 0, cdnsSeqn = 0;
};

// `earlier`: the build this one updates (its archives stay listed and
// unchanged content keeps its place). `withFileIndex`: see SyntheticLayout.
SyntheticBuild makeBuild(const QList<SyntheticFile> &files, const QString &versionsName, quint32 buildId,
                         const SyntheticBuild *earlier = nullptr, bool withFileIndex = true);
SyntheticBuild makeBuild(const QList<SyntheticFile> &files, const QString &versionsName, quint32 buildId,
                         const SyntheticLayout &layout, const SyntheticBuild *earlier = nullptr);

// A loose-object index (fileindex.h) of `objects`: 4 KiB blocks of 20-byte
// entries (key, 4-byte big-endian size, no offset field), the TOC and the
// footer with a zero offset width; `name` is set to the MD5 of the footer.
QByteArray looseObjectIndex(QList<SyntheticObject> objects, Md5 &name, SyntheticIndexFacts *facts = nullptr);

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

// A native function a managed assembly imports through [DllImport], and
// the element type its method returns (ECMA-335 II.23.1.16: 0x01 void,
// 0x08 int32, 0x0C float32, 0x0D float64, 0x0E string, 0x18 native int,
// 0x11 a value type: the assembly's enum or, with returnsStruct, its struct).
struct SyntheticImport {
    QByteArray module;
    QByteArray entryPoint;
    quint8 returns = 0x08;
    bool returnsStruct = false;
};

// A minimal .NET assembly (a PE32 DLL with a CLI header and metadata) whose
// only content is one type with one P/Invoke method per import, so the
// launch area's import reader and the stand-in installer's coverage check
// see a game that imports exactly `imports`. Written from ECMA-335, 6th
// edition, partition II: 25 (the PE file), 24.2 (the metadata root, the #~
// stream, the #Strings and #Blob heaps), 23.2.1 (the method signatures)
// and 22 (Module, TypeRef, TypeDef, MethodDef, ModuleRef and ImplMap rows:
// one type with the methods, an enum and a struct to return), not from the
// reader. `padding` bytes of
// filler after the metadata make different files of the same imports.
QByteArray managedAssembly(const QList<SyntheticImport> &imports, int padding = 0);

// The stand-ins bin/build made next to the program under test
// (<build root>/stubs), or $TAVERN_STUBS_DIR; empty when neither exists.
QString builtStandIns();
// One import the built stand-ins cover: the first module and the first
// function of the first library in their manifest.
std::optional<SyntheticImport> coveredImport(const QString &standInsDir);

} // namespace tavern::test
