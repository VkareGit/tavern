// SPDX-License-Identifier: GPL-3.0-or-later
#include "settingsfile.h"

#include "atomicfile.h"
#include "launchspec.h"
#include "objectstore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>

#include <functional>

namespace tavern::app {

namespace {

QString xdgBase(const char *variable, const char *fallback)
{
    const QString value = qEnvironmentVariable(variable);
    if (!value.isEmpty() && QDir::isAbsolutePath(value))
        return QDir::cleanPath(value);
    return QDir::homePath() + QLatin1Char('/') + QLatin1String(fallback);
}

const char *qualityName(SettingsValues::GraphicsQuality quality)
{
    switch (quality) {
    case SettingsValues::GraphicsQuality::Low: return "low";
    case SettingsValues::GraphicsQuality::Medium: return "medium";
    case SettingsValues::GraphicsQuality::High: return "high";
    }
    return "low";
}

const char *screenModeName(SettingsValues::ScreenMode mode)
{
    switch (mode) {
    case SettingsValues::ScreenMode::Game: return "game";
    case SettingsValues::ScreenMode::Window: return "window";
    case SettingsValues::ScreenMode::Fullscreen: return "fullscreen";
    }
    return "game";
}

// Reads one key into `target` when it is there; false (with the reason)
// when it is there but unusable.
class Reader {
public:
    Reader(const QJsonObject &object, const QString &path) : m_object(object), m_path(path) {}

    bool text(const char *key, QString &target, const std::function<QString(const QString &)> &check = {})
    {
        if (!m_object.contains(key))
            return true;
        const QJsonValue value = m_object.value(key);
        if (!value.isString())
            return refuse(key, "is not text");
        if (check) {
            const QString problem = check(value.toString());
            if (!problem.isEmpty())
                return refuse(key, problem);
        }
        target = value.toString();
        return true;
    }

    bool flag(const char *key, bool &target)
    {
        if (!m_object.contains(key))
            return true;
        if (!m_object.value(key).isBool())
            return refuse(key, "is not true or false");
        target = m_object.value(key).toBool();
        return true;
    }

    bool refuse(const char *key, const QString &why)
    {
        m_reason = QStringLiteral("%1: \"%2\" %3").arg(m_path, QLatin1String(key), why);
        return false;
    }
    QString reason() const { return m_reason; }

private:
    const QJsonObject &m_object;
    QString m_path;
    QString m_reason;
};

QString oneOf(const QString &value, const QStringList &choices)
{
    return choices.contains(value) ? QString() : QStringLiteral("is \"%1\", not one of %2").arg(value, choices.join(", "));
}

} // namespace

QString defaultSettingsPath()
{
    return xdgBase("XDG_CONFIG_HOME", ".config") + QStringLiteral("/tavern/settings.json");
}

Locations defaultLocations()
{
    Locations locations;
    locations.gameDirectory = xdgBase("XDG_DATA_HOME", ".local/share") + QStringLiteral("/tavern/hearthstone");
    locations.store = defaultStoreRoot();
    locations.gameHome = launch::defaultGameHomeRoot();
    locations.standIns = QCoreApplication::applicationDirPath() + QStringLiteral("/stubs");
    return locations;
}

Locations mergedLocations(const Locations &base, const Locations &over)
{
    const auto pick = [](const QString &a, const QString &b) { return b.isEmpty() ? a : b; };
    return Locations{pick(base.gameDirectory, over.gameDirectory), pick(base.store, over.store), pick(base.gameHome, over.gameHome),
                     pick(base.standIns, over.standIns)};
}

SettingsFile parseSettings(const QByteArray &bytes, const QStringList &gameLocales, const QString &path)
{
    SettingsFile file;
    file.exists = true;
    // A NUL is never part of JSON text (RFC 8259), but Qt's reader takes it
    // and loses what follows it in a key, so the file Tavern wrote back from
    // such a one no longer read as the same settings (found by fuzz_settings).
    if (const qsizetype nul = bytes.indexOf('\0'); nul >= 0) {
        file.unreadable = QStringLiteral("%1: not JSON at byte %2: a NUL byte").arg(path).arg(nul);
        return file;
    }
    // A byte order mark is fine at the start of the file. Inside it, Qt's
    // reader lists a key that starts with one without it, and then finds no
    // value under that name, so the setting would be lost on reading and
    // come back on the next write (found by fuzz_settings).
    constexpr QByteArrayView bom("\xef\xbb\xbf");
    if (const qsizetype mark = bytes.indexOf(bom, bytes.startsWith(bom) ? bom.size() : 0); mark >= 0) {
        file.unreadable = QStringLiteral("%1: a byte order mark at byte %2").arg(path).arg(mark);
        return file;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError) {
        file.unreadable = QStringLiteral("%1: not JSON at byte %2: %3").arg(path).arg(error.offset).arg(error.errorString());
        return file;
    }
    if (!document.isObject()) {
        file.unreadable = QStringLiteral("%1: not a JSON object").arg(path);
        return file;
    }
    const QJsonObject object = document.object();
    if (object.contains("format") && (!object.value("format").isDouble() || object.value("format").toInt() > settingsFormat)) {
        file.unreadable = QStringLiteral("%1: format %2 is newer than this Tavern understands")
                              .arg(path, object.value("format").toVariant().toString());
        return file;
    }

    SettingsValues values;
    Reader read(object, path);
    QString quality = qualityName(values.graphicsQuality);
    bool ok = read.text("region", values.region, [](const QString &v) { return oneOf(v, Settings::regions()); }) &&
              read.text("gameLocale", values.gameLocale, [&gameLocales](const QString &v) { return oneOf(v, gameLocales); }) &&
              read.flag("updateBeforePlaying", values.updateBeforePlaying) &&
              read.text("graphicsQuality", quality, [](const QString &v) { return oneOf(v, {"low", "medium", "high"}); }) &&
              read.flag("vsync", values.vsync) &&
              read.text("commandPrefix", values.commandPrefix,
                        [](const QString &v) {
                            // The trimmed value is the one kept (below), so it is
                            // the one checked (found by fuzz_settings).
                            const SettingsIssue issue = Settings::checkCommandPrefix(v.trimmed());
                            return issue.ok() ? QString()
                                   : issue.problem == SettingsIssue::Problem::LineBreak ? QStringLiteral("holds a line break or another control character")
                                                                                        : QStringLiteral("opens a quote it does not close");
                        }) &&
              read.text("environment", values.environment,
                        [](const QString &v) {
                            const SettingsIssue issue = Settings::checkEnvironment(v);
                            return issue.ok() ? QString() : QStringLiteral("line %1 cannot be used (%2)").arg(issue.line).arg(issue.detail);
                        }) &&
              read.flag("closeOnLaunch", values.closeOnLaunch) &&
              read.text("illustration", values.illustration, [](const QString &v) { return oneOf(v, Settings::illustrations()); }) &&
              read.flag("firelight", values.firelight) &&
              read.flag("loginPageStyle", values.loginPageStyle);
    QString screenMode = screenModeName(values.screenMode);
    ok = ok && read.text("screenMode", screenMode, [](const QString &v) { return oneOf(v, {"game", "window", "fullscreen"}); }) &&
         read.text("windowSize", values.windowSize, [](const QString &v) {
             return v.isEmpty() ? QString() : oneOf(v, Settings::windowSizes());
         });
    values.screenMode = screenMode == "window"       ? SettingsValues::ScreenMode::Window
                        : screenMode == "fullscreen" ? SettingsValues::ScreenMode::Fullscreen
                                                     : SettingsValues::ScreenMode::Game;
    // The game's options: names Tavern does not know are kept for a newer
    // Tavern (settingsObject writes them back); a known name with a value
    // outside its range makes the file unreadable, as any other bad value.
    if (ok && object.contains("game")) {
        if (!object.value("game").isObject()) {
            ok = read.refuse("game", QStringLiteral("is not an object"));
        } else {
            const QJsonObject game = object.value("game").toObject();
            for (auto it = game.begin(); it != game.end() && ok; ++it) {
                if (!Settings::gameSetting(it.key()))
                    continue;
                const QJsonValue value = it.value();
                if (!value.isDouble() || double(value.toInt()) != value.toDouble() ||
                    !Settings::gameValueValid(it.key(), value.toInt()))
                    ok = read.refuse("game", QStringLiteral("names %1 with a value Tavern cannot use").arg(it.key()));
                else
                    values.game.insert(it.key(), value.toInt());
            }
        }
    }
    if (ok && object.contains("frameRateLimit")) {
        const QJsonValue limit = object.value("frameRateLimit");
        if (!limit.isDouble() || !Settings::frameRateLimits().contains(limit.toInt()) || double(limit.toInt()) != limit.toDouble())
            ok = read.refuse("frameRateLimit", QStringLiteral("is not one of the offered limits"));
        else
            values.frameRateLimit = limit.toInt();
    }
    if (ok && object.contains("locations")) {
        if (!object.value("locations").isObject()) {
            ok = read.refuse("locations", QStringLiteral("is not an object"));
        } else {
            const QJsonObject paths = object.value("locations").toObject();
            Reader where(paths, path + QStringLiteral(": locations"));
            // A path from "/", without NUL. Not QDir::isAbsolutePath, which
            // also takes ":name", a path into Qt's own resources (found by
            // fuzz_settings).
            const auto absolute = [](const QString &v) {
                return v.startsWith(QLatin1Char('/')) && !v.contains(QChar(0)) ? QString() : QStringLiteral("is not an absolute path");
            };
            ok = where.text("gameDirectory", file.locations.gameDirectory, absolute) && where.text("store", file.locations.store, absolute) &&
                 where.text("gameHome", file.locations.gameHome, absolute) && where.text("standIns", file.locations.standIns, absolute);
            if (!ok) {
                file.unreadable = where.reason();
                file.locations = {};
                return file;
            }
        }
    }
    if (!ok) {
        file.unreadable = read.reason();
        return file;
    }
    values.graphicsQuality = quality == "high"     ? SettingsValues::GraphicsQuality::High
                             : quality == "medium" ? SettingsValues::GraphicsQuality::Medium
                                                   : SettingsValues::GraphicsQuality::Low;
    values.commandPrefix = values.commandPrefix.trimmed();
    file.values = values;
    file.raw = object;
    return file;
}

SettingsFile readSettingsFile(const QString &path, const QStringList &gameLocales)
{
    auto bytes = game::readSmallFile(path, maxSettingsBytes);
    if (!bytes) {
        SettingsFile file;
        if (bytes.failure().kind == game::GameError::NotFound)
            return file;
        file.exists = true;
        file.unreadable = bytes.failure().message;
        return file;
    }
    return parseSettings(bytes.value(), gameLocales, path);
}

QJsonObject settingsObject(const SettingsValues &values, const QJsonObject &raw)
{
    QJsonObject object = raw;
    object.insert("format", settingsFormat);
    object.insert("region", values.region);
    object.insert("gameLocale", values.gameLocale);
    object.insert("updateBeforePlaying", values.updateBeforePlaying);
    object.insert("graphicsQuality", QLatin1String(qualityName(values.graphicsQuality)));
    object.insert("frameRateLimit", values.frameRateLimit);
    object.insert("vsync", values.vsync);
    object.insert("commandPrefix", values.commandPrefix);
    object.insert("environment", values.environment);
    object.insert("closeOnLaunch", values.closeOnLaunch);
    object.insert("illustration", values.illustration);
    object.insert("firelight", values.firelight);
    object.insert("screenMode", QLatin1String(screenModeName(values.screenMode)));
    object.insert("windowSize", values.windowSize);
    object.insert("loginPageStyle", values.loginPageStyle);
    QJsonObject game = raw.value("game").toObject();
    for (const GameSetting &setting : Settings::gameSettings())
        game.remove(setting.name);
    for (auto it = values.game.cbegin(); it != values.game.cend(); ++it)
        game.insert(it.key(), it.value());
    object.insert("game", game);
    return object;
}

QString writeSettingsFile(const QString &path, const SettingsValues &values, const QJsonObject &raw)
{
    const QString directory = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(directory))
        return QStringLiteral("cannot create %1").arg(directory);
    const QByteArray bytes = QJsonDocument(settingsObject(values, raw)).toJson(QJsonDocument::Indented);
    auto written = game::writeFileAtomically(
        path, std::span(reinterpret_cast<const unsigned char *>(bytes.constData()), std::size_t(bytes.size())), 0600);
    return written ? QString() : written.failure().message;
}

} // namespace tavern::app
