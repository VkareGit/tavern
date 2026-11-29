// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where the tests find the recorded server responses. The path is compiled
// in (tests/fixtures.pri), so the tests run from any directory; the
// environment variable TAVERN_FIXTURES points them at another copy.

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace tavern::test {

// The first recorded build. The parser tests' hand-checked numbers are for
// it (see its index.json); tests/plan's everyRecordedBuild checks every
// recorded build against the numbers beside it (recordedBuilds below).
inline constexpr char recordedBuild[] = "ngdp/37.0.2.256589.255790-eu";

inline QString fixturePath(const QString &relative)
{
    const QString root = qEnvironmentVariableIsSet("TAVERN_FIXTURES") ? qEnvironmentVariable("TAVERN_FIXTURES")
                                                                      : QStringLiteral(TAVERN_FIXTURES_DIR);
    return root + QLatin1Char('/') + relative;
}

// A file of the recorded build, or an empty array if it cannot be read; the
// tests check the size they expect, so a missing file fails loudly.
inline QByteArray recordedFile(const QString &name)
{
    QFile file(fixturePath(QLatin1String(recordedBuild) + QLatin1Char('/') + name));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

// Every recorded build: each directory under ngdp/ that bin/record-fixtures
// wrote (it holds an index.json), as "ngdp/<version>-<region>", sorted. The
// tests find new builds here instead of naming one; TAVERN_FIXTURES points
// them at another fixture tree (bin/watch-game-version does, for a build
// recorded but not yet copied into fixtures/).
inline QStringList recordedBuilds()
{
    QStringList builds;
    const QDir root(fixturePath(QStringLiteral("ngdp")));
    for (const QString &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
        if (QFileInfo::exists(root.filePath(name + QStringLiteral("/index.json"))))
            builds.append(QStringLiteral("ngdp/") + name);
    return builds;
}

} // namespace tavern::test
