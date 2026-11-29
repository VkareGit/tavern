#include "settings.h"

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
    // The three the game's client.config knows (src/game, doc-8 F5).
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

QStringList Settings::reservedVariables()
{
    // What the launch gives the game in place of the session's own
    // (doc-8 F3); a user value would be overwritten, so it is refused here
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
    return {};
}

QStringList Settings::splitCommandPrefix(const QString &prefix)
{
    QStringList words;
    QString word;
    bool inWord = false;
    QChar quote;
    bool escaped = false;
    for (const QChar c : prefix) {
        if (escaped) {
            word += c;
            escaped = false;
            continue;
        }
        if (quote == '\'') {
            if (c == '\'')
                quote = QChar();
            else
                word += c;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            inWord = true;
            continue;
        }
        if (quote == '"') {
            if (c == '"')
                quote = QChar();
            else
                word += c;
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            inWord = true;
            continue;
        }
        if (c.isSpace()) {
            if (inWord)
                words.append(word);
            word.clear();
            inWord = false;
            continue;
        }
        word += c;
        inWord = true;
    }
    if (inWord)
        words.append(word);
    return words;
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
    case Field::UpdateBeforePlaying:
    case Field::VSync:
    case Field::CloseOnLaunch:
    case Field::Firelight:
        return choice(value.typeId() == QMetaType::Bool);
    case Field::CommandPrefix:
        return checkCommandPrefix(value.toString());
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
