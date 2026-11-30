// SPDX-License-Identifier: GPL-3.0-or-later
// tavern-synthetic-build: the standard synthetic builds (tests/synthetic/
// syntheticgame.h) written as recordings, in the layout bin/record-fixtures
// writes for a real build, so every tool that reads a recording reads them:
//
//   tavern-synthetic-build --out DIR [--seed N] [--region eu] [--locale enUS]
//                          [--with-file-index] [--base-only]
//
// DIR gets one directory per build, <version>-<region>: the base build and
// its update. Each holds the two patch-service tables, both configs, the
// encoding table, the install manifest, the first archive's index and the
// sample of objects record-fixtures keeps, with its index.json and an
// expected.json of the numbers the generator declares. The same seed writes
// the same bytes on every machine. Prints the directories, one per line.

#include <QDir>
#include <QStringList>

#include <cstdio>

#include "recording.h"
#include "syntheticgame.h"

namespace {

int usage(const char *problem)
{
    std::fprintf(stderr,
                 "tavern-synthetic-build: %s\n"
                 "usage: tavern-synthetic-build --out DIR [--seed N] [--region eu] [--locale enUS] [--with-file-index] [--base-only]\n",
                 problem);
    return 2;
}

} // namespace

int main(int argc, char **argv)
{
    QStringList arguments;
    for (int i = 1; i < argc; ++i)
        arguments.append(QString::fromLocal8Bit(argv[i]));
    QString out;
    quint64 seed = tavern::test::standardSeed;
    tavern::test::RecordingOptions options;
    bool baseOnly = false;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        const auto value = [&]() -> std::optional<QString> {
            if (i + 1 >= arguments.size())
                return std::nullopt;
            return arguments.at(++i);
        };
        if (argument == QLatin1String("--help") || argument == QLatin1String("-h")) {
            std::printf("usage: tavern-synthetic-build --out DIR [--seed N] [--region eu] [--locale enUS] [--with-file-index] "
                        "[--base-only]\n");
            return 0;
        } else if (argument == QLatin1String("--out")) {
            const auto given = value();
            if (!given)
                return usage("--out needs a directory");
            out = *given;
        } else if (argument == QLatin1String("--seed")) {
            const auto given = value();
            bool ok = false;
            seed = given ? given->toULongLong(&ok) : 0;
            if (!ok)
                return usage("--seed needs a number");
        } else if (argument == QLatin1String("--region") || argument == QLatin1String("--locale")) {
            const auto given = value();
            if (!given || given->isEmpty())
                return usage("--region and --locale need a value");
            (argument == QLatin1String("--region") ? options.region : options.locale) = given->toLatin1();
        } else if (argument == QLatin1String("--with-file-index")) {
            options.withFileIndex = true;
        } else if (argument == QLatin1String("--base-only")) {
            baseOnly = true;
        } else {
            return usage(qPrintable(QStringLiteral("unknown argument %1").arg(argument)));
        }
    }
    if (out.isEmpty())
        return usage("--out is required");
    if (!QDir().mkpath(out))
        return usage("cannot make the output directory");
    const tavern::test::StandardBuilds &builds = tavern::test::standardBuilds(seed);
    std::printf("%s\n", qPrintable(tavern::test::writeRecording(builds.base, out, options)));
    if (!baseOnly)
        std::printf("%s\n", qPrintable(tavern::test::writeRecording(builds.update, out, options)));
    return 0;
}
