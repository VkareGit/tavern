// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the user can change outside the game, as the window sees
// it: typed values, a problem for an input that cannot be used, and whether
// the last change reached the disk.
//
// Settings decides what is valid and when to write; how values are written
// (one JSON file, replaced atomically) is the backend's business, reached
// through the Writer it hands in. The window never writes anything itself.
//
// Rules the window relies on:
//  - A valid change applies at once and is written at once; there is no
//    "Apply" button. An invalid one changes nothing and comes back as a
//    SettingsIssue, so the field can say what is wrong.
//  - A failed write keeps the new value for this session and says so
//    (saveState Failed); retrySave() tries again. A write may end after
//    change() returns (writeFinished); until then the state is unchanged.
//  - When the settings file exists but cannot be read, the backend loads
//    the defaults with a reason, and nothing is written (saveState
//    Unreadable) until the user asks for it with replaceUnreadable(), so a
//    file the user may still repair is never overwritten by defaults.
//  - Regions, frame rate limits and illustrations are fixed lists; the game
//    locales come from the backend (the game names its own 15).
//  - The game's own options (src/game/gameoptions.h) are written into the
//    game's options file only when Tavern starts the game, so never while it
//    runs. Screen mode and window size are not in that file (the game
//    overwrites a size written there before it starts); they become the
//    Unity player's start arguments. The rest are named in gameSettings():
//    a missing name means "the game decides", and the backend writes a key
//    only when its setting changed in Tavern (src/game/gameoptions.h).

#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <functional>

namespace tavern::app {

// Why an input was refused. A value type, so a field can hold on to it.
class SettingsIssue {
    Q_GADGET
    Q_PROPERTY(Problem problem MEMBER problem)
    Q_PROPERTY(int line MEMBER line)
    Q_PROPERTY(QString detail MEMBER detail)
    Q_PROPERTY(bool ok READ ok)

public:
    enum class Problem {
        None,
        UnknownChoice,    // not one of the offered values
        UnbalancedQuote,  // the command prefix opens a quote it does not close
        BadVariableLine,  // an environment line without NAME=
        BadVariableName,  // NAME is not letters, digits and _ (not starting with a digit)
        ReservedVariable, // Tavern sets this one itself (HOME, USER, XDG_*_HOME)
        DuplicateVariable,
        LineBreak,        // the command prefix holds a line break, NUL or other control character
    };
    Q_ENUM(Problem)

    Problem problem = Problem::None;
    int line = 0;   // 1-based line of the environment text, 0 when not about a line
    QString detail; // the variable name or the offending value, for the message
    bool ok() const { return problem == Problem::None; }
    bool operator==(const SettingsIssue &) const = default;
};

struct SettingsValues {
    Q_GADGET

public:
    enum class GraphicsQuality { Low, Medium, High };
    Q_ENUM(GraphicsQuality)
    // How the game's window opens: as the game decides (as it was last
    // time), in a window, or on the full screen.
    enum class ScreenMode { Game, Window, Fullscreen };
    Q_ENUM(ScreenMode)

    QString region = "eu";
    QString gameLocale = "enUS";
    bool updateBeforePlaying = true;
    // Low is what the game is known to draw right on Linux: in our trials
    // even Low logs one unsupported shader, and the game still played.
    GraphicsQuality graphicsQuality = GraphicsQuality::Low;
    // Frames per second; 0 leaves the limit to the game.
    int frameRateLimit = 0;
    bool vsync = true;
    QString commandPrefix;
    // NAME=value lines, kept as typed so comments and order survive.
    QString environment;
    bool closeOnLaunch = false;
    QString illustration = "fireside";
    bool firelight = true;
    ScreenMode screenMode = ScreenMode::Game;
    // "1920x1080", or empty for the game's own size.
    QString windowSize;
    // The game's options by gameSettings() name; a missing name: the game
    // decides.
    QMap<QString, int> game;
    // The cosmetic style on Battle.net's login page (src/login pagestyle.h).
    bool loginPageStyle = true;
    // Tell the person when a newer Tavern is out (src/releasecheck); only a
    // Tavern that runs from an AppImage looks.
    bool tavernReleaseNotice = true;

    bool operator==(const SettingsValues &) const = default;
};

// One of the game's options on the settings page, by the name
// Tavern keeps it under. The values are Tavern's own: a volume in percent, a
// switch 0 or 1, a choice its number; src/game/gameoptions.cpp turns them
// into the game's spelling.
struct GameSetting {
    enum class Kind { Volume, Switch, Choice };
    QString name;
    Kind kind = Kind::Switch;
    int minimum = 0;
    int maximum = 1;
};

class Settings : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString region READ region NOTIFY changed)
    Q_PROPERTY(QString gameLocale READ gameLocale NOTIFY changed)
    Q_PROPERTY(bool updateBeforePlaying READ updateBeforePlaying NOTIFY changed)
    Q_PROPERTY(int graphicsQuality READ graphicsQuality NOTIFY changed)
    Q_PROPERTY(int frameRateLimit READ frameRateLimit NOTIFY changed)
    Q_PROPERTY(bool vsync READ vsync NOTIFY changed)
    Q_PROPERTY(QString commandPrefix READ commandPrefix NOTIFY changed)
    Q_PROPERTY(QString environment READ environment NOTIFY changed)
    Q_PROPERTY(bool closeOnLaunch READ closeOnLaunch NOTIFY changed)
    Q_PROPERTY(QString illustration READ illustration NOTIFY changed)
    Q_PROPERTY(bool firelight READ firelight NOTIFY changed)
    Q_PROPERTY(int screenMode READ screenMode NOTIFY changed)
    Q_PROPERTY(QString windowSize READ windowSize NOTIFY changed)
    // name -> value of every game option Tavern sets; a missing name: the
    // game decides.
    Q_PROPERTY(QVariantMap game READ game NOTIFY changed)
    Q_PROPERTY(bool loginPageStyle READ loginPageStyle NOTIFY changed)
    Q_PROPERTY(bool tavernReleaseNotice READ tavernReleaseNotice NOTIFY changed)

    Q_PROPERTY(QStringList regions READ regions CONSTANT)
    Q_PROPERTY(QStringList gameLocales READ gameLocales NOTIFY choicesChanged)
    Q_PROPERTY(QList<int> frameRateLimits READ frameRateLimits CONSTANT)
    Q_PROPERTY(QStringList illustrations READ illustrations CONSTANT)
    Q_PROPERTY(QStringList windowSizes READ windowSizes CONSTANT)

    Q_PROPERTY(SaveState saveState READ saveState NOTIFY saveStateChanged)
    // Why the last write failed, or why the file could not be read; in
    // English from the backend, shown under "Show details".
    Q_PROPERTY(QString saveError READ saveError NOTIFY saveStateChanged)
    // Grows with every successful write, so the window can say "Saved" each
    // time and not only on the first.
    Q_PROPERTY(int saveCount READ saveCount NOTIFY saveStateChanged)

    // The text fields keep their last refusal until a good value replaces it.
    Q_PROPERTY(tavern::app::SettingsIssue commandPrefixIssue READ commandPrefixIssue NOTIFY issuesChanged)
    Q_PROPERTY(tavern::app::SettingsIssue environmentIssue READ environmentIssue NOTIFY issuesChanged)

public:
    enum class Field {
        Region,
        GameLocale,
        UpdateBeforePlaying,
        GraphicsQuality,
        FrameRateLimit,
        VSync,
        CommandPrefix,
        Environment,
        CloseOnLaunch,
        Illustration,
        Firelight,
        ScreenMode,
        WindowSize,
        // {"name": a gameSettings() name, "value": an int, or null for "the
        // game decides"}
        GameOption,
        LoginPageStyle,
        TavernReleaseNotice,
    };
    Q_ENUM(Field)
    enum class SaveState { Saved, Failed, Unreadable };
    Q_ENUM(SaveState)

    // Starts writing the values. The result comes back through
    // writeFinished(), at once or later (the real backend writes on a
    // thread of its own, so a slow disk never stalls the window).
    using Writer = std::function<void(const SettingsValues &)>;

    explicit Settings(Writer writer, QObject *parent = nullptr);

    // From the backend: what was read, the locales the game offers and, when
    // the file was there but unreadable, the reason. Writes nothing.
    void load(const SettingsValues &values, const QStringList &gameLocales, const QString &unreadableReason = {});

    const SettingsValues &values() const { return m_values; }
    QString region() const { return m_values.region; }
    QString gameLocale() const { return m_values.gameLocale; }
    bool updateBeforePlaying() const { return m_values.updateBeforePlaying; }
    int graphicsQuality() const { return int(m_values.graphicsQuality); }
    int frameRateLimit() const { return m_values.frameRateLimit; }
    bool vsync() const { return m_values.vsync; }
    QString commandPrefix() const { return m_values.commandPrefix; }
    QString environment() const { return m_values.environment; }
    bool closeOnLaunch() const { return m_values.closeOnLaunch; }
    QString illustration() const { return m_values.illustration; }
    bool firelight() const { return m_values.firelight; }
    int screenMode() const { return int(m_values.screenMode); }
    QString windowSize() const { return m_values.windowSize; }
    QVariantMap game() const;
    bool loginPageStyle() const { return m_values.loginPageStyle; }
    bool tavernReleaseNotice() const { return m_values.tavernReleaseNotice; }

    static QStringList regions();
    QStringList gameLocales() const { return m_gameLocales; }
    static QList<int> frameRateLimits();
    static QStringList illustrations();
    static QStringList windowSizes();
    static const QList<GameSetting> &gameSettings();
    static const GameSetting *gameSetting(const QString &name);
    // Whether `value` may be stored under `name`.
    static bool gameValueValid(const QString &name, int value);

    SaveState saveState() const { return m_saveState; }
    QString saveError() const { return m_saveError; }
    int saveCount() const { return m_saveCount; }
    SettingsIssue commandPrefixIssue() const { return m_commandPrefixIssue; }
    SettingsIssue environmentIssue() const { return m_environmentIssue; }

    // Validates and, when valid, applies and writes. Returns the problem
    // (ok() when there is none).
    Q_INVOKABLE tavern::app::SettingsIssue change(tavern::app::Settings::Field field, const QVariant &value);
    // The same check without changing anything, for a field being typed in.
    Q_INVOKABLE tavern::app::SettingsIssue check(tavern::app::Settings::Field field, const QVariant &value) const;
    // Both start a write; true when it has ended well by the time they
    // return (always so with a writer that answers at once).
    Q_INVOKABLE bool retrySave();
    Q_INVOKABLE bool replaceUnreadable();

    // The end of a write the Writer started: an empty string, or why it
    // failed (in English, naming the file). Writes end in the order they
    // were started; the last one to end decides the save state.
    void writeFinished(const QString &error);

    // The language's own name ("Deutsch", "English (United Kingdom)"), from
    // Qt's locale data, so no language name is written into the app.
    Q_INVOKABLE QString localeName(const QString &code) const;

    static SettingsIssue checkCommandPrefix(const QString &prefix);
    static SettingsIssue checkEnvironment(const QString &text);
    // The words of a command prefix as the launch splits them
    // (launch::splitCommandPrefix: quotes and backslashes, words separated by
    // spaces and tabs); empty when checkCommandPrefix() is not ok.
    static QStringList splitCommandPrefix(const QString &prefix);
    // The environment text as NAME=value entries for the launch: blank lines
    // and # comments skipped, as checkEnvironment() reads them.
    static QStringList environmentEntries(const QString &text);
    static QStringList reservedVariables();

signals:
    void changed();
    void choicesChanged();
    void saveStateChanged();
    void issuesChanged();

private:
    void write();
    void setIssue(Field field, const SettingsIssue &issue);
    void setSaveState(SaveState state, const QString &error);

    Writer m_writer;
    SettingsValues m_values;
    QStringList m_gameLocales;
    SaveState m_saveState = SaveState::Saved;
    QString m_saveError;
    int m_saveCount = 0;
    // replaceUnreadable() started a write that has not ended yet.
    bool m_replacing = false;
    SettingsIssue m_commandPrefixIssue;
    SettingsIssue m_environmentIssue;
};

} // namespace tavern::app
