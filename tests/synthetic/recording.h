// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A synthetic build written to disk as a recording: the directory layout,
// file names and index.json that bin/record-fixtures writes for a real
// build (src/engine/tactsource.h describes the names), so RecordedSource,
// `tavern plan --fixtures`, tools/fake_patch_service.py,
// tools/verify_fixture_formats.py and tools/referee read it unchanged. The
// sample of objects follows record-fixtures' choice: the first archive's
// index, and for the files the install selects (OSX, the locale,
// Production) the smallest archived file of each ESpec with its archive's
// index and its byte range, and the smallest loose file.
//
// Beside it goes an expected.json with the numbers tools/verify_fixture_
// formats.py measures for a real build, here declared by the generator
// from what it wrote ("generated_by": "tavern-synthetic-build"); the
// script measuring the same numbers from the bytes is the check that the
// two agree (tests/generator).

#include <QJsonObject>
#include <QString>

#include "syntheticbuild.h"

namespace tavern::test {

inline constexpr char syntheticGenerator[] = "tavern-synthetic-build";

struct RecordingOptions {
    QByteArray region = "eu";
    QByteArray locale = "enUS";
    // The patch service the tables are said to come from (index.json).
    QByteArray patchService = "http://patch.invalid:1119/hsb";
    // Also the loose-object index the CDN config names, which
    // bin/record-fixtures does not record (role "loose object index").
    bool withFileIndex = false;
};

struct RecordedSample {
    // The file name in the recording, e.g. "<archive>.<first>-<last>.range".
    QString file;
    QByteArray role;
    QByteArray forPath;
    SyntheticObject object;
};

// The objects record-fixtures would keep for `build`, in its order.
QList<RecordedSample> recordedSamples(const SyntheticBuild &build, const RecordingOptions &options = {});

// Writes `build` into <root>/<versionsName>-<region> and returns that
// directory; qFatal when it cannot write (a test's setup failing).
QString writeRecording(const SyntheticBuild &build, const QString &root, const RecordingOptions &options = {});

// The expected.json of that directory.
QJsonObject expectedFacts(const SyntheticBuild &build, const RecordingOptions &options = {});

// The standard builds (syntheticgame.h) written once per process under a
// temporary directory: the base build's directory, and the root holding
// both builds' directories.
QString standardRecording();
QString standardRecordingRoot();
// The update's directory.
QString standardUpdateRecording();

} // namespace tavern::test
