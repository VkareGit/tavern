// SPDX-License-Identifier: GPL-3.0-or-later
// Written from card doc-8 ("Karta: uruchomienie gry") F5, card doc-7 fact 6
// and card doc-4; see clientconfig.h for the layout and the merge rule.

#include "clientconfig.h"

#include "atomicfile.h"
#include "keyvaluelines.h"

#include <QLatin1StringView>

#include <array>

namespace tavern::game {

namespace {

// Tavern's keys, in the order of reference/game/client.config.
constexpr std::array<const char *, 4> managedKeys = {"Aurora.ClientCheck", "Aurora.Env.Override", "Aurora.Env",
                                                     "Localization.Locale"};

bool isManaged(QByteArrayView line)
{
    for (const char *key : managedKeys) {
        if (hasKey(line, QByteArrayView(key)))
            return true;
    }
    return false;
}

} // namespace

std::optional<Region> regionFromName(QStringView name)
{
    if (name == QLatin1StringView("eu"))
        return Region::Eu;
    if (name == QLatin1StringView("us"))
        return Region::Us;
    if (name == QLatin1StringView("kr"))
        return Region::Kr;
    return std::nullopt;
}

QString nameOf(Region region)
{
    switch (region) {
    case Region::Eu:
        return QStringLiteral("eu");
    case Region::Us:
        return QStringLiteral("us");
    case Region::Kr:
        return QStringLiteral("kr");
    }
    return {};
}

QString hostOf(Region region)
{
    // The three host names are string constants of Assembly-CSharp.dll; the
    // game opened TCP port 1119 to each (doc-8 F5). Logging in was seen only
    // on eu.
    return nameOf(region) + QLatin1StringView(".actual.battle.net");
}

const QStringList &knownLocales()
{
    // The UTF-16 strings of the form xxYY in Assembly-CSharp.dll that name a
    // real locale (the others it holds, such as coHH, are not locales). See
    // the report of task 31 for the command that lists them.
    static const QStringList locales = {
        QStringLiteral("deDE"), QStringLiteral("enGB"), QStringLiteral("enUS"), QStringLiteral("esES"),
        QStringLiteral("esMX"), QStringLiteral("frFR"), QStringLiteral("itIT"), QStringLiteral("jaJP"),
        QStringLiteral("koKR"), QStringLiteral("plPL"), QStringLiteral("ptBR"), QStringLiteral("ruRU"),
        QStringLiteral("thTH"), QStringLiteral("zhCN"), QStringLiteral("zhTW"),
    };
    return locales;
}

QString clientConfigPath(const QString &gameDirectory)
{
    return gameDirectory + QLatin1StringView("/client.config");
}

GameResult<QByteArray> clientConfigText(Region region, QStringView locale, QByteArrayView existing)
{
    if (!knownLocales().contains(locale))
        return makeFailure(GameError::Unsupported,
                           QLatin1StringView("client.config: unknown locale ") + locale.toString());

    QByteArray text;
    text += "Aurora.ClientCheck=false\n";
    text += "Aurora.Env.Override=1\n";
    text += "Aurora.Env=" + hostOf(region).toLatin1() + '\n';
    text += "Localization.Locale=" + locale.toLatin1() + '\n';
    for (QByteArray line : splitLines(existing)) {
        if (line.trimmed().isEmpty() || isManaged(line))
            continue;
        // A line that ended "\r\r\n" still ends in "\r" after splitLines;
        // copied as it is, it would come out as a CRLF line, and the next
        // regeneration would change the file again (found by fuzz_gamefiles).
        while (line.endsWith('\r'))
            line.chop(1);
        text += line + '\n';
    }
    return text;
}

QString clientConfigProblem(QByteArrayView text, std::optional<Region> region, QStringView locale, QString *host)
{
    const QByteArrayList lines = splitLines(text);
    QString problems;
    for (const char *key : managedKeys) {
        QList<QByteArray> values;
        for (const QByteArray &line : lines)
            if (hasKey(line, QByteArrayView(key)))
                values.append(line.mid(line.indexOf('=') + 1).trimmed());
        const QLatin1StringView name(key);
        if (values.isEmpty()) {
            problems += name + QLatin1StringView(" is missing; ");
            continue;
        }
        if (values.size() > 1) {
            problems += name + QLatin1StringView(" is set ") + QString::number(values.size()) + QLatin1StringView(" times; ");
            continue;
        }
        const QString value = QString::fromUtf8(values.front());
        QStringList allowed;
        if (name == QLatin1StringView("Aurora.ClientCheck")) {
            allowed = {QStringLiteral("false")};
        } else if (name == QLatin1StringView("Aurora.Env.Override")) {
            allowed = {QStringLiteral("1")};
        } else if (name == QLatin1StringView("Aurora.Env")) {
            if (host)
                *host = value;
            if (region)
                allowed = {hostOf(*region)};
            else
                allowed = {hostOf(Region::Eu), hostOf(Region::Us), hostOf(Region::Kr)};
        } else {
            allowed = locale.isEmpty() ? knownLocales() : QStringList{locale.toString()};
        }
        if (!allowed.contains(value))
            problems += name + QLatin1StringView(" is '") + value.left(64) + QLatin1StringView("', not ") + allowed.join(QLatin1StringView(" or ")).left(200)
                        + QLatin1StringView("; ");
    }
    if (problems.endsWith(QLatin1StringView("; ")))
        problems.chop(2);
    return problems;
}

GameStatus writeClientConfig(const QString &gameDirectory, Region region, QStringView locale)
{
    const QString path = clientConfigPath(gameDirectory);
    QByteArray existing;
    if (auto read = readSmallFile(path, maxClientConfigSize); read)
        existing = std::move(read).value();
    else if (read.failure().kind != GameError::NotFound)
        return read.failure();

    const auto text = clientConfigText(region, locale, existing);
    if (!text)
        return text.failure();
    const auto bytes = std::span(reinterpret_cast<const unsigned char *>(text->constData()),
                                 static_cast<std::size_t>(text->size()));
    return writeFileAtomically(path, bytes, 0644);
}

} // namespace tavern::game
