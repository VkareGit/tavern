#pragma once

// Where the tests find the recorded server responses. The path is compiled
// in (tests/fixtures.pri), so the tests run from any directory; the
// environment variable TAVERN_FIXTURES points them at another copy.

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QtGlobal>

namespace tavern::test {

// The recorded build every parser test checks against (see its index.json).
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

} // namespace tavern::test
