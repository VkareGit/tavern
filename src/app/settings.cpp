// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.h"

#include "launchspec.h"

#include <QLocale>
#include <QRegularExpression>
#include <QSet>

namespace tavern::app {

namespace {

SettingsIssue issue(SettingsIssue::Problem problem, int line = 0, const QString &detail = {})
{
    SettingsIssue result;
    result.problem = problem;
    result.line = line;
    result.detail = detail;
    return result;
}

// The first letter of a language name in upper case: Qt gives "polski",
// "español", but a list of languages reads better with capitals, as the
// game's own language menu shows them.
QString capitalised(const QString &name)
{
    return name.isEmpty() ? name : name.left(1).toUpper() + name.mid(1);
}

// The xxYY game locale as a Qt locale name.
QLocale qtLocale(const QString &code)
{
    return QLocale(code.left(2) + "_" + code.mid(2));
}

} // namespace

Settings::Settings(Writer writer, QObject *parent) : QObject(parent), m_writer(std::move(writer)) {}

QStringList Settings::regions()
{
    // The three the game's client.config knows (src/game/clientconfig.h: the hosts of the game's Assembly-CSharp.dll).
    return {"eu", "us", "kr"};
}

QList<int> Settings::frameRateLimits()
{
    return {0, 30, 60, 120, 144};
}

QStringList Settings::illustrations()
{
    // The window's illustrations (qml/Illustrations.qml names their files).
    return {"fireside", "hearth", "table"};
}

QStringList Settings::windowSizes()
{
    // Common 16:9 sizes the game's own menu offers (its Assembly-CSharp.dll: the menu
    // keeps modes at least 1024 wide and between 4:3 and 16:9).
    return {"1280x720", "1600x900", "1920x1080", "2560x1440"};
}

const QList<GameSetting> &Settings::gameSettings()
{
    // The rows of tools/game_options_keys.json that can be set from outside
    // (the names and types of the game's Assembly-CSharp.dll). Not here: graphics quality, the frame rate limit and
    // vsync (fields of their own), the window's size and mode (start
    // arguments), "sound"/"music", which the game turns back on at every
    // start (a volume of 0 mutes instead), and "msaa", which only permits
    // the cameras' anti-aliasing: the sample count is the quality profile's,
    // one (none) on Low, so the switch changes nothing at Tavern's default.
    using K = GameSetting::Kind;
    static const QList<GameSetting> all = {
        {"soundVolume", K::Volume, 0, 100},
        {"musicVolume", K::Volume, 0, 100},
        {"effectsVolume", K::Volume, 0, 100},
        {"dialogueVolume", K::Volume, 0, 100},
        {"ambienceVolume", K::Volume, 0, 100},
        {"monoSound", K::Switch, 0, 1},
        {"backgroundSound", K::Switch, 0, 1},
        {"screenShake", K::Switch, 0, 1},
        {"streamerMode", K::Switch, 0, 1},
        {"narrativeAutoplay", K::Switch, 0, 1},
        {"signatureText", K::Choice, 0, 3},
    };
    return all;
}

const GameSetting *Settings::gameSetting(const QString &name)
{
    for (const GameSetting &setting : gameSettings())
        if (setting.name == name)
            return &setting;
    return nullptr;
}

bool Settings::gameValueValid(const QString &name, int value)
{
    const GameSetting *setting = gameSetting(name);
    return setting && value >= setting->minimum && value <= setting->maximum;
}

QVariantMap Settings::game() const
{
    QVariantMap map;
    for (auto it = m_values.game.cbegin(); it != m_values.game.cend(); ++it)
        map.insert(it.key(), it.value());
    return map;
}

QStringList Settings::reservedVariables()
{
    // What the launch gives the game in place of the session's own
    // (src/game/gamehome.h); a user value would be overwritten, so it is refused here
    // rather than silently ignored.
    return {"HOME", "USER", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"};
}

void Settings::load(const SettingsValues &values, const QStringList &gameLocales, const QString &unreadableReason)
{
    const bool valuesDiffer = !(values == m_values);
    m_values = values;
    if (gameLocales != m_gameLocales) {
        m_gameLocales = gameLocales;
        emit choicesChanged();
    }
    setIssue(Field::CommandPrefix, {});
    setIssue(Field::Environment, {});
    m_replacing = false;
    setSaveState(unreadableReason.isEmpty() ? SaveState::Saved : SaveState::Unreadable, unreadableReason);
    if (valuesDiffer)
        emit changed();
}

SettingsIssue Settings::checkCommandPrefix(const QString &prefix)
{
    // A shell's quoting, which is what a user copies from a guide
    // ("gamescope -f --", "env 'A B'=1 mangohud"): single quotes take
    // everything literally, double quotes and the bare word honour a
    // backslash.
    QChar quote;
    bool escaped = false;
    for (const QChar c : prefix) {
        if (escaped) {
            escaped = false;
            continue;
        }
        if (quote == '\'') {
            if (c == '\'')
                quote = QChar();
            continue;
        }
        if (c == '\\') {
            escaped = true;
            continue;
        }
        if (quote == '"') {
            if (c == '"')
                quote = QChar();
            continue;
        }
        if (c == '\'' || c == '"')
            quote = c;
    }
    if (!quote.isNull() || escaped)
        return issue(SettingsIssue::Problem::UnbalancedQuote, 0, quote.isNull() ? QString("\\") : QString(quote));
    // The rest is the launch's own rule (no line break, NUL or other control
    // character), so a prefix accepted here never fails at the start.
    if (!launch::splitCommandPrefix(prefix))
        return issue(SettingsIssue::Problem::LineBreak, 0, {});
    return {};
}

QStringList Settings::splitCommandPrefix(const QString &prefix)
{
    // The words the launch will run (src/launch/launchspec.h), so the words
    // shown are the words started.
    const auto words = launch::splitCommandPrefix(prefix);
    return words ? *words : QStringList();
}

SettingsIssue Settings::checkEnvironment(const QString &text)
{
    static const QRegularExpression name("^[A-Za-z_][A-Za-z0-9_]*$");
    const QStringList reserved = reservedVariables();
    QSet<QString> seen;
    const QStringList lines = text.split('\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i).trimmed();
        const int number = int(i + 1);
        // Blank lines and # comments let the user keep notes and switch a
        // variable off without losing it.
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        const qsizetype equals = line.indexOf('=');
        if (equals <= 0)
            return issue(SettingsIssue::Problem::BadVariableLine, number, line);
        const QString key = line.left(equals).trimmed();
        if (!name.match(key).hasMatch())
            return issue(SettingsIssue::Problem::BadVariableName, number, key);
        if (reserved.contains(key))
            return issue(SettingsIssue::Problem::ReservedVariable, number, key);
        if (seen.contains(key))
            return issue(SettingsIssue::Problem::DuplicateVariable, number, key);
        seen.insert(key);
    }
    return {};
}

QStringList Settings::environmentEntries(const QString &text)
{
    QStringList entries;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const qsizetype equals = line.indexOf(QLatin1Char('='));
        if (equals <= 0)
            continue;
        entries.append(line.left(equals).trimmed() + QLatin1Char('=') + line.mid(equals + 1));
    }
    return entries;
}

SettingsIssue Settings::check(Field field, const QVariant &value) const
{
    const auto choice = [&value](bool known) {
        return known ? SettingsIssue{} : issue(SettingsIssue::Problem::UnknownChoice, 0, value.toString());
    };
    switch (field) {
    case Field::Region:
        return choice(regions().contains(value.toString()));
    case Field::GameLocale:
        return choice(m_gameLocales.contains(value.toString()));
    case Field::GraphicsQuality: {
        bool ok = false;
        const int quality = value.toInt(&ok);
        return choice(ok && quality >= int(SettingsValues::GraphicsQuality::Low) &&
                      quality <= int(SettingsValues::GraphicsQuality::High));
    }
    case Field::FrameRateLimit: {
        bool ok = false;
        const int limit = value.toInt(&ok);
        return choice(ok && frameRateLimits().contains(limit));
    }
    case Field::Illustration:
        return choice(illustrations().contains(value.toString()));
    case Field::ScreenMode: {
        bool ok = false;
        const int mode = value.toInt(&ok);
        return choice(ok && mode >= int(SettingsValues::ScreenMode::Game) && mode <= int(SettingsValues::ScreenMode::Fullscreen));
    }
    case Field::WindowSize:
        return choice(value.toString().isEmpty() || windowSizes().contains(value.toString()));
    case Field::GameOption: {
        const QVariantMap entry = value.toMap();
        const QString name = entry.value("name").toString();
        const QVariant given = entry.value("value");
        if (!gameSetting(name))
            return issue(SettingsIssue::Problem::UnknownChoice, 0, name);
        if (!given.isValid() || given.isNull())
            return {};
        bool ok = false;
        const int number = given.toInt(&ok);
        return choice(ok && double(number) == given.toDouble() && gameValueValid(name, number));
    }
    case Field::UpdateBeforePlaying:
    case Field::VSync:
    case Field::CloseOnLaunch:
    case Field::Firelight:
    case Field::LoginPageStyle:
    case Field::TavernReleaseNotice:
        return choice(value.typeId() == QMetaType::Bool);
    case Field::CommandPrefix:
        // The value kept is the trimmed one, so that is the one checked:
        // "y\\ " passes, but trimmed it ends in a backslash (found by
        // fuzz_settings).
        return checkCommandPrefix(value.toString().trimmed());
    case Field::Environment:
        return checkEnvironment(value.toString());
    }
    return issue(SettingsIssue::Problem::UnknownChoice);
}

SettingsIssue Settings::change(Field field, const QVariant &value)
{
    const SettingsIssue problem = check(field, value);
    setIssue(field, problem);
    if (!problem.ok())
        return problem;

    SettingsValues next = m_values;
    switch (field) {
    case Field::Region: next.region = value.toString(); break;
    case Field::GameLocale: next.gameLocale = value.toString(); break;
    case Field::UpdateBeforePlaying: next.updateBeforePlaying = value.toBool(); break;
    case Field::GraphicsQuality: next.graphicsQuality = SettingsValues::GraphicsQuality(value.toInt()); break;
    case Field::FrameRateLimit: next.frameRateLimit = value.toInt(); break;
    case Field::VSync: next.vsync = value.toBool(); break;
    case Field::CommandPrefix: next.commandPrefix = value.toString().trimmed(); break;
    case Field::Environment: next.environment = value.toString(); break;
    case Field::CloseOnLaunch: next.closeOnLaunch = value.toBool(); break;
    case Field::Illustration: next.illustration = value.toString(); break;
    case Field::Firelight: next.firelight = value.toBool(); break;
    case Field::ScreenMode: next.screenMode = SettingsValues::ScreenMode(value.toInt()); break;
    case Field::WindowSize: next.windowSize = value.toString(); break;
    case Field::GameOption: {
        const QVariantMap entry = value.toMap();
        const QVariant given = entry.value("value");
        if (!given.isValid() || given.isNull())
            next.game.remove(entry.value("name").toString());
        else
            next.game.insert(entry.value("name").toString(), given.toInt());
        break;
    }
    case Field::LoginPageStyle: next.loginPageStyle = value.toBool(); break;
    case Field::TavernReleaseNotice: next.tavernReleaseNotice = value.toBool(); break;
    }
    if (next == m_values)
        return problem;
    m_values = next;
    emit changed();
    // An unreadable file is left alone until the user chooses to replace it;
    // the change still applies for this session.
    if (m_saveState != SaveState::Unreadable || m_replacing)
        write();
    return problem;
}

bool Settings::retrySave()
{
    if (m_saveState != SaveState::Failed)
        return false;
    write();
    return m_saveState == SaveState::Saved;
}

bool Settings::replaceUnreadable()
{
    if (m_saveState != SaveState::Unreadable)
        return false;
    // From here on every change is written: the user chose to replace the
    // file. The state stays Unreadable until this write ends.
    m_replacing = true;
    write();
    return m_saveState == SaveState::Saved;
}

QString Settings::localeName(const QString &code) const
{
    const QLocale locale = qtLocale(code);
    if (locale.language() == QLocale::C)
        return code;
    const QString name = capitalised(locale.nativeLanguageName());
    // The country only where another of the game's locales has the same
    // name (Qt says "British English" and "American English", but
    // "español" for both Spanish ones), so the list stays short and plain.
    for (const QString &other : m_gameLocales)
        if (other != code && capitalised(qtLocale(other).nativeLanguageName()) == name)
            return name + " (" + locale.nativeTerritoryName() + ")";
    return name;
}

void Settings::write()
{
    if (!m_writer) {
        writeFinished("no place to save settings");
        return;
    }
    m_writer(m_values);
}

void Settings::writeFinished(const QString &error)
{
    m_replacing = false;
    if (error.isEmpty()) {
        ++m_saveCount;
        m_saveState = SaveState::Saved;
        m_saveError.clear();
        emit saveStateChanged();
    } else {
        setSaveState(SaveState::Failed, error);
    }
}

void Settings::setIssue(Field field, const SettingsIssue &problem)
{
    SettingsIssue *slot = field == Field::CommandPrefix ? &m_commandPrefixIssue
                        : field == Field::Environment   ? &m_environmentIssue
                                                        : nullptr;
    if (!slot || *slot == problem)
        return;
    *slot = problem;
    emit issuesChanged();
}

void Settings::setSaveState(SaveState state, const QString &error)
{
    if (state == m_saveState && error == m_saveError)
        return;
    m_saveState = state;
    m_saveError = error;
    emit saveStateChanged();
}

} // namespace tavern::app
