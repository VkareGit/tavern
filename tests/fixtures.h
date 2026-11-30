// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where the tests find their builds: the synthetic ones every checkout has,
// and recordings of Blizzard's servers, which are not part of the
// repository. bin/record-fixtures writes a recording into build/recordings
// (TAVERN_RECORDINGS names another place; the default is compiled in by
// tests/fixtures.pri, so the tests run from any directory), and
// bin/reference-manifest writes the reference install's file list there.
//
// A test that holds the hand-checked numbers of one recorded build
// (recordedBuild) skips with one line when that recording is not there
// (TAVERN_REQUIRE_RECORDING). Everything else runs on the synthetic builds
// (tests/synthetic), and on every recording that is present as well
// (buildsUnderTest).

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "recording.h"

namespace tavern::test {

// The recording the hand-checked numbers are for (its index.json gives
// what was fetched when).
inline constexpr char recordedBuild[] = "37.0.2.256589.255790-eu";

inline QString recordingsRoot()
{
    return qEnvironmentVariableIsSet("TAVERN_RECORDINGS") ? qEnvironmentVariable("TAVERN_RECORDINGS")
                                                          : QStringLiteral(TAVERN_RECORDINGS_DIR);
}

inline QString recordedDirectory()
{
    return recordingsRoot() + QLatin1Char('/') + QLatin1String(recordedBuild);
}

inline bool haveRecording()
{
    return QFileInfo::exists(recordedDirectory() + QStringLiteral("/index.json"));
}

// The line a recording-only check skips with.
inline QString recordingMissing()
{
    return QStringLiteral("needs the recording of build %1 in %2 (bin/record-fixtures writes recordings there; "
                          "TAVERN_RECORDINGS names another place)")
        .arg(QLatin1String(recordedBuild), recordingsRoot());
}

#define TAVERN_REQUIRE_RECORDING()                                                                               \
    do {                                                                                                         \
        if (!tavern::test::haveRecording())                                                                      \
            QSKIP(qPrintable(tavern::test::recordingMissing()));                                                 \
    } while (false)

// A file of the recorded build, or an empty array if it cannot be read; the
// tests check the size they expect, so a missing file fails loudly.
inline QByteArray recordedFile(const QString &name)
{
    QFile file(recordedDirectory() + QLatin1Char('/') + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

// Every recording present: each directory under the recordings root that
// bin/record-fixtures wrote (it holds an index.json), as an absolute path,
// sorted. The tests find new builds here instead of naming one.
inline QStringList recordedBuilds()
{
    QStringList builds;
    const QDir root(recordingsRoot());
    for (const QString &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
        if (QFileInfo::exists(root.filePath(name + QStringLiteral("/index.json"))))
            builds.append(root.filePath(name));
    return builds;
}

// The reference install's list of files (bin/reference-manifest), beside
// the recordings: "<md5>\t<size>\t<path>" per file.
inline QString referenceManifestPath()
{
    return recordingsRoot() + QStringLiteral("/reference-manifest.tsv");
}

inline QString referenceManifestMissing()
{
    return QStringLiteral("needs %1 (bin/reference-manifest writes it from a copy of the game) and the recording of build %2")
        .arg(referenceManifestPath(), QLatin1String(recordedBuild));
}

#define TAVERN_REQUIRE_REFERENCE_MANIFEST()                                                                      \
    do {                                                                                                         \
        if (!tavern::test::haveRecording() || !QFileInfo::exists(tavern::test::referenceManifestPath()))         \
            QSKIP(qPrintable(tavern::test::referenceManifestMissing()));                                         \
    } while (false)

// Unity's package excerpts, recorded the same way outside the repository:
// the release API's answer for one Unity version, and the header with the
// table of contents, the table of contents inflated, and the first entries
// and trailer of the payload of that version's "Linux Build Support (Mono)"
// package. tests/unity/record-excerpts fetches them from Unity's servers
// into <recordings>/unity/<version> and writes source.json beside them. The
// tests that hold their hand-checked numbers skip with one line without
// them; the rest run on generated packages (tests/unity/testpackages.h).
inline constexpr char recordedUnityVersion[] = "6000.3.11f1";

inline QString unityRecordingDirectory()
{
    return recordingsRoot() + QStringLiteral("/unity/") + QLatin1String(recordedUnityVersion);
}

inline bool haveUnityRecording()
{
    return QFileInfo::exists(unityRecordingDirectory() + QStringLiteral("/source.json"));
}

inline QString unityRecordingMissing()
{
    return QStringLiteral("needs Unity's package excerpts for %1 in %2 (tests/unity/record-excerpts fetches them there; "
                          "TAVERN_RECORDINGS names another place)")
        .arg(QLatin1String(recordedUnityVersion), unityRecordingDirectory());
}

#define TAVERN_REQUIRE_UNITY_RECORDING()                                                                         \
    do {                                                                                                         \
        if (!tavern::test::haveUnityRecording())                                                                 \
            QSKIP(qPrintable(tavern::test::unityRecordingMissing()));                                            \
    } while (false)

// A file of the Unity recording, or an empty array; the tests check the size
// they expect.
inline QByteArray unityRecordedFile(const QString &name)
{
    QFile file(unityRecordingDirectory() + QLatin1Char('/') + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

struct BuildUnderTest {
    // A data tag: "synthetic", "synthetic update" or the recording's name.
    QString name;
    QString directory;
    bool synthetic = false;
};

// The builds a test that holds for any build runs on: the two standard
// synthetic builds, then every recording present.
inline QList<BuildUnderTest> buildsUnderTest()
{
    QList<BuildUnderTest> builds{{QStringLiteral("synthetic"), standardRecording(), true},
                                 {QStringLiteral("synthetic update"), standardUpdateRecording(), true}};
    for (const QString &directory : recordedBuilds())
        builds.append({QFileInfo(directory).fileName(), directory, false});
    return builds;
}

// A file of any build's directory, or an empty array.
inline QByteArray buildFile(const QString &directory, const QString &name)
{
    QFile file(directory + QLatin1Char('/') + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

// The records of a build's index.json, in its order.
inline QList<QJsonObject> buildRecords(const QString &directory)
{
    QList<QJsonObject> records;
    const QJsonArray files = QJsonDocument::fromJson(buildFile(directory, QStringLiteral("index.json"))).object().value(QLatin1String("files")).toArray();
    for (const QJsonValue &value : files)
        records.append(value.toObject());
    return records;
}

// The name of the first file of `role` ("build config", "encoding table",
// "archive index", ...) in a build's index.json; empty when there is none.
inline QString buildFileOfRole(const QString &directory, const QString &role)
{
    for (const QJsonObject &record : buildRecords(directory))
        if (record.value(QLatin1String("role")).toString() == role)
            return record.value(QLatin1String("file")).toString();
    return {};
}

inline QByteArray buildFileByRole(const QString &directory, const QString &role)
{
    return buildFile(directory, buildFileOfRole(directory, role));
}

// A build's expected.json.
inline QJsonObject buildExpected(const QString &directory)
{
    return QJsonDocument::fromJson(buildFile(directory, QStringLiteral("expected.json"))).object();
}

} // namespace tavern::test
