// SPDX-License-Identifier: GPL-3.0-or-later
#include "foldercommands.h"

#include "canceltoken.h"
#include "foldercheck.h"
#include "foldermove.h"
#include "resolver.h"
#include "space.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSocketNotifier>

#include <atomic>
#include <csignal>
#include <memory>

#include <fcntl.h>
#include <unistd.h>

namespace tavern::locations {

namespace {

// TAVERN_CRASH_AT=<point>[:<n>]: SIGKILL at the n-th visit of the point.
std::function<void(QStringView)> crashInjection()
{
    const QString spec = qEnvironmentVariable("TAVERN_CRASH_AT");
    if (spec.isEmpty())
        return {};
    const qsizetype colon = spec.indexOf(u':');
    const QString point = colon < 0 ? spec : spec.left(colon);
    const int at = colon < 0 ? 1 : spec.mid(colon + 1).toInt();
    auto count = std::make_shared<int>(0);
    return [point, at, count](QStringView name) {
        if (name == point && ++*count >= at)
            ::kill(::getpid(), SIGKILL);
    };
}

// Ctrl+C and SIGTERM cancel the token through the event loop (a self-pipe,
// as tavern install does); a second one ends the process at once, which a
// move survives (the next start recovers it).
int stopPipe[2] = {-1, -1};
// Also seen by the copy between its chunks (foldermove.h MoveRequest::stop):
// a lock-free atomic is safe to set from a signal handler.
std::atomic<bool> stopAsked{false};
static_assert(std::atomic<bool>::is_always_lock_free);

extern "C" void onFolderStop(int)
{
    stopAsked.store(true);
    const char byte = 1;
    [[maybe_unused]] const ssize_t written = ::write(stopPipe[1], &byte, 1);
}

class StopOnSignal {
public:
    explicit StopOnSignal(CancelToken &token)
    {
        if (::pipe2(stopPipe, O_CLOEXEC | O_NONBLOCK) != 0)
            return;
        m_notifier = std::make_unique<QSocketNotifier>(stopPipe[0], QSocketNotifier::Read);
        QObject::connect(m_notifier.get(), &QSocketNotifier::activated, m_notifier.get(), [&token] {
            char buffer[16];
            while (::read(stopPipe[0], buffer, sizeof buffer) > 0) {
            }
            token.cancel();
        });
        struct sigaction action{};
        action.sa_handler = onFolderStop;
        sigemptyset(&action.sa_mask);
        action.sa_flags = static_cast<int>(SA_RESETHAND | SA_RESTART);
        ::sigaction(SIGINT, &action, &m_oldInt);
        ::sigaction(SIGTERM, &action, &m_oldTerm);
        m_installed = true;
    }
    ~StopOnSignal()
    {
        if (m_installed) {
            ::sigaction(SIGINT, &m_oldInt, nullptr);
            ::sigaction(SIGTERM, &m_oldTerm, nullptr);
        }
        m_notifier.reset();
        for (int &fd : stopPipe)
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
    }
    StopOnSignal(const StopOnSignal &) = delete;
    StopOnSignal &operator=(const StopOnSignal &) = delete;

private:
    std::unique_ptr<QSocketNotifier> m_notifier;
    struct sigaction m_oldInt{};
    struct sigaction m_oldTerm{};
    bool m_installed = false;
};

QString gigabytes(qint64 bytes)
{
    return QStringLiteral("%1 GB").arg(double(bytes) / 1e9, 0, 'f', 1);
}

// A path as a shell takes it: as it is when plain, else in single quotes.
QString shellQuoted(const QString &path)
{
    static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9_/.,+:@%=-]+$"));
    if (plain.match(path).hasMatch())
        return path;
    QString quoted = path;
    quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}

QJsonObject placesJson(const Places &places)
{
    return QJsonObject{{QStringLiteral("gameDir"), places.gameDirectory},
                       {QStringLiteral("gameHome"), places.gameHome},
                       {QStringLiteral("store"), places.store}};
}

QString sourceName(Source source)
{
    switch (source) {
    case Source::Explicit: return QStringLiteral("options");
    case Source::Folder: return QStringLiteral("folder");
    case Source::Custom: return QStringLiteral("custom");
    case Source::NotChosen: return QStringLiteral("not-chosen");
    case Source::Unreadable: return QStringLiteral("unreadable");
    case Source::Moving: return QStringLiteral("moving");
    }
    return QStringLiteral("unknown");
}

struct FolderOptions {
    QString settings;
    QString set;
    QString move;
    bool allowLittleRoom = false;
    bool replace = false;
    bool forgetMove = false;
};

// After the entries a choice leaves where they are: a move does too.
QString movedAlongSentence(const QStringList &names)
{
    return names.size() == 1 ? QStringLiteral("A move of the folder leaves it there too.")
                             : QStringLiteral("A move of the folder leaves them there too.");
}

// The refusal's end when a new folder inside the one asked for would do
// (foldercheck.h): that folder and the exact command that uses it.
QString suggestionTail(const QString &suggestion, const QString &command, const FolderOptions &options)
{
    if (suggestion.isEmpty())
        return {};
    QString line = QStringLiteral("tavern folder %1 %2").arg(command, shellQuoted(suggestion));
    if (options.replace)
        line += QStringLiteral(" --replace");
    if (options.allowLittleRoom)
        line += QStringLiteral(" --allow-little-room");
    if (!options.settings.isEmpty())
        line += QStringLiteral(" --settings ") + shellQuoted(absolutePath(options.settings));
    return QStringLiteral("; a new folder inside it would do: %1. To use it: %2").arg(shownPath(suggestion), line);
}

std::optional<FolderOptions> parseFolderOptions(const CommandContext &context, int &status)
{
    FolderOptions options;
    const QStringList &arguments = context.arguments;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        if (argument == QLatin1String("--allow-little-room")) {
            options.allowLittleRoom = true;
            continue;
        }
        if (argument == QLatin1String("--replace")) {
            options.replace = true;
            continue;
        }
        if (argument == QLatin1String("--forget-move")) {
            options.forgetMove = true;
            continue;
        }
        QString *target = argument == QLatin1String("--settings") ? &options.settings
                        : argument == QLatin1String("--set")      ? &options.set
                        : argument == QLatin1String("--move")     ? &options.move
                                                                  : nullptr;
        if (!target) {
            status = commandFailed(context, QStringLiteral("'folder' does not take '%1'; run 'tavern help'").arg(argument));
            return std::nullopt;
        }
        if (i + 1 >= arguments.size() || arguments.at(i + 1).isEmpty()) {
            status = commandFailed(context, QStringLiteral("'%1' needs a value").arg(argument));
            return std::nullopt;
        }
        *target = arguments.at(++i);
    }
    if (int(!options.set.isEmpty()) + int(!options.move.isEmpty()) + int(options.forgetMove) > 1) {
        status = commandFailed(context, QStringLiteral("give one of --set, --move and --forget-move"));
        return std::nullopt;
    }
    if (options.replace && options.set.isEmpty()) {
        status = commandFailed(context, QStringLiteral("--replace goes with --set DIR"));
        return std::nullopt;
    }
    return options;
}

int show(const CommandContext &context, const QString &settings)
{
    const Layout layout = resolve(Overrides{settings, {}, {}, {}, {}, {}});
    QJsonObject json{{QStringLiteral("chosen"), layout.chosen()},
                     {QStringLiteral("source"), sourceName(layout.source)},
                     {QStringLiteral("settings"), layout.settingsPath},
                     {QStringLiteral("standIns"), layout.standIns}};
    QString text;
    QTextStream out(&text);
    if (layout.source == Source::Folder) {
        json.insert(QStringLiteral("folder"), layout.folder);
        out << "Tavern folder: " << layout.folder << '\n';
    } else if (layout.source == Source::Custom) {
        out << "separate places, from " << layout.settingsPath << ":\n";
    } else if (layout.source == Source::NotChosen) {
        const QString proposed = proposedFolder();
        out << "no Tavern folder is chosen yet; 'tavern folder --set DIR' chooses one (proposed: " << proposed << ")\n";
        json.insert(QStringLiteral("proposed"), proposed);
    } else {
        return commandFailed(context, layout.problem,
                             QJsonObject{{QStringLiteral("kind"), layout.source == Source::Moving ? QStringLiteral("moving") : QStringLiteral("settings")}});
    }
    if (layout.chosen()) {
        json.insert(QStringLiteral("places"), placesJson(layout.places));
        out << "  game:        " << layout.places.gameDirectory << '\n'
            << "  game's home: " << layout.places.gameHome << '\n'
            << "  store:       " << layout.places.store << '\n';
    } else {
        const FoundInstall found = findEarlierInstall();
        if (found.any()) {
            json.insert(QStringLiteral("found"), QJsonObject{{QStringLiteral("folder"), found.folder},
                                                             {QStringLiteral("game"), found.game},
                                                             {QStringLiteral("version"), found.version},
                                                             {QStringLiteral("home"), found.home},
                                                             {QStringLiteral("store"), found.store},
                                                             {QStringLiteral("token"), found.token},
                                                             {QStringLiteral("places"), placesJson(found.places)}});
            out << "an earlier install is in " << found.folder << "; 'tavern folder --set " << found.folder
                << "' keeps using it where it is\n";
        }
    }
    if (layout.pendingMove) {
        const PendingMove &pending = *layout.pendingMove;
        json.insert(QStringLiteral("pendingMove"), QJsonObject{{QStringLiteral("from"), pending.from},
                                                               {QStringLiteral("to"), pending.to},
                                                               {QStringLiteral("switched"), pending.switched},
                                                               {QStringLiteral("waitingFor"), pending.waitingFor},
                                                               {QStringLiteral("leftBehind"), pending.leftBehind}});
    }
    if (layout.missing) {
        json.insert(QStringLiteral("missing"), true);
        json.insert(QStringLiteral("missingReason"), layout.missingReason);
    }
    // A folder derived from older settings, with entries of someone else's:
    // named as a choice names them.
    if (!layout.foreign.isEmpty()) {
        json.insert(QStringLiteral("foreign"), QJsonArray::fromStringList(layout.foreign));
        out << "  note: " << keptSentence(layout.foreign, layout.folder) << ' ' << movedAlongSentence(layout.foreign) << '\n';
    }
    if (!layout.problem.isEmpty()) {
        json.insert(QStringLiteral("problem"), layout.problem);
        out << "  note: " << layout.problem << '\n';
    }
    out.flush();
    return commandSucceeded(context, json, text);
}

int forget(const CommandContext &context, const FolderOptions &options)
{
    const ForgetOutcome outcome = forgetMove(options.settings.isEmpty() ? defaultSettingsPath() : absolutePath(options.settings));
    if (!outcome.ok)
        return commandFailed(context, outcome.error, QJsonObject{{QStringLiteral("kind"), outcome.kind}});
    QJsonObject json{{QStringLiteral("forgotten"), outcome.forgotten}};
    QString text;
    if (outcome.forgotten) {
        json.insert(QStringLiteral("leftBehind"), outcome.leftBehind);
        text = QStringLiteral("the unfinished move is forgotten; Tavern no longer looks after %1. Remove it by hand once you no longer need it\n")
                   .arg(outcome.leftBehind);
    } else {
        if (!outcome.message.isEmpty())
            json.insert(QStringLiteral("message"), outcome.message);
        text = outcome.message.isEmpty() ? QStringLiteral("no move of the Tavern folder is waiting\n")
                                         : QStringLiteral("no move is waiting any more: %1\n").arg(outcome.message);
    }
    return commandSucceeded(context, json, text);
}

int set(const CommandContext &context, const FolderOptions &options)
{
    const ChoiceOutcome outcome = chooseFolder(options.settings.isEmpty() ? defaultSettingsPath() : absolutePath(options.settings), options.set,
                                               options.allowLittleRoom, crashInjection(), {}, options.replace);
    if (!outcome.ok) {
        QString message = outcome.error;
        if (outcome.finding == Finding::LittleRoom)
            message += QStringLiteral(" (about %1 more while it downloads); give --allow-little-room to choose it anyway")
                           .arg(gigabytes(downloadBytes));
        message += suggestionTail(outcome.suggestion, QStringLiteral("--set"), options);
        QJsonObject json{{QStringLiteral("kind"), outcome.kind}, {QStringLiteral("folder"), outcome.folder}};
        if (!outcome.suggestion.isEmpty())
            json.insert(QStringLiteral("suggestion"), outcome.suggestion);
        return commandFailed(context, message, json);
    }
    QJsonObject json{{QStringLiteral("folder"), outcome.folder}, {QStringLiteral("keptEarlier"), outcome.keptEarlier}};
    QString text = QStringLiteral("Tavern folder: %1%2\n").arg(outcome.folder, outcome.keptEarlier ? QStringLiteral(" (the earlier install stays in use)") : QString());
    if (!outcome.foreign.isEmpty()) {
        json.insert(QStringLiteral("foreign"), QJsonArray::fromStringList(outcome.foreign));
        text += QStringLiteral("  note: %1 %2\n").arg(keptSentence(outcome.foreign, outcome.folder), movedAlongSentence(outcome.foreign));
    }
    if (!outcome.error.isEmpty()) {
        json.insert(QStringLiteral("problem"), outcome.error);
        text += QStringLiteral("  note: %1\n").arg(outcome.error);
    }
    return commandSucceeded(context, json, text);
}

int move(const CommandContext &context, const FolderOptions &options)
{
    CancelToken token;
    const StopOnSignal stop(token);
    MoveRequest request;
    request.settingsPath = options.settings.isEmpty() ? defaultSettingsPath() : absolutePath(options.settings);
    request.to = options.move;
    request.cancel = &token;
    stopAsked.store(false);
    request.stop = &stopAsked;
    request.checkpoint = crashInjection();
    QElapsedTimer clock;
    clock.start();
    qint64 lastPrint = -100000;
    MoveProgress::Stage lastStage = MoveProgress::Stage::Done;
    request.onProgress = [&](const MoveProgress &progress) {
        // The signal notifier needs the loop to turn.
        QCoreApplication::processEvents();
        const qint64 now = clock.elapsed();
        if (progress.stage == lastStage && now - lastPrint < (context.json ? 250 : 1000))
            return;
        lastStage = progress.stage;
        lastPrint = now;
        static const char *const names[] = {"preparing", "copying", "comparing", "removing", "done"};
        const char *stage = names[int(progress.stage)];
        if (context.json) {
            context.out << QJsonDocument(QJsonObject{{QStringLiteral("event"), QStringLiteral("progress")},
                                                     {QStringLiteral("stage"), QLatin1String(stage)},
                                                     {QStringLiteral("bytes"), double(progress.bytesDone)},
                                                     {QStringLiteral("bytesTotal"), double(progress.bytesTotal)},
                                                     {QStringLiteral("files"), double(progress.filesDone)},
                                                     {QStringLiteral("filesTotal"), double(progress.filesTotal)}})
                               .toJson(QJsonDocument::Compact)
                        << '\n';
        } else if (progress.bytesTotal > 0) {
            context.out << stage << ": " << gigabytes(progress.bytesDone) << " of " << gigabytes(progress.bytesTotal) << '\n';
        } else {
            context.out << stage << '\n';
        }
        context.out.flush();
    };
    // What stays where it is, said before the first step.
    request.onKept = [&context](const QString &from, const QStringList &kept) {
        if (kept.isEmpty())
            return;
        if (context.json)
            context.out << QJsonDocument(QJsonObject{{QStringLiteral("event"), QStringLiteral("kept")},
                                                     {QStringLiteral("kept"), QJsonArray::fromStringList(kept)},
                                                     {QStringLiteral("message"), keptSentence(kept, from)}})
                               .toJson(QJsonDocument::Compact)
                        << '\n';
        else
            context.out << keptSentence(kept, from) << '\n';
        context.out.flush();
    };
    const MoveOutcome outcome = moveFolder(request);
    if (outcome.cancelled) {
        const QString message = outcome.error;
        if (context.json)
            context.err << QJsonDocument(QJsonObject{{QStringLiteral("error"), message}, {QStringLiteral("cancelled"), true}}).toJson(QJsonDocument::Compact)
                        << '\n';
        else
            context.err << "tavern: " << message << '\n';
        context.err.flush();
        return 130;
    }
    if (!outcome.ok) {
        QJsonObject json{{QStringLiteral("kind"), outcome.kind}};
        if (!outcome.suggestion.isEmpty())
            json.insert(QStringLiteral("suggestion"), outcome.suggestion);
        return commandFailed(context, outcome.error + suggestionTail(outcome.suggestion, QStringLiteral("--move"), options), json);
    }
    QJsonObject json{{QStringLiteral("event"), QStringLiteral("result")},
                     {QStringLiteral("from"), outcome.from},
                     {QStringLiteral("folder"), outcome.to},
                     {QStringLiteral("copied"), outcome.copied},
                     {QStringLiteral("bytes"), double(outcome.bytes)}};
    QString text = QStringLiteral("moved %1 to %2%3\n").arg(outcome.from, outcome.to, outcome.copied ? QStringLiteral(" (copied and compared)") : QString());
    if (!outcome.kept.isEmpty()) {
        json.insert(QStringLiteral("kept"), QJsonArray::fromStringList(outcome.kept));
        text += QStringLiteral("  %1\n").arg(keptSentence(outcome.kept, outcome.from, true));
    }
    if (!outcome.error.isEmpty()) {
        json.insert(QStringLiteral("problem"), outcome.error);
        text += QStringLiteral("  note: %1\n").arg(outcome.error);
    }
    return commandSucceeded(context, json, text);
}

int runFolder(const CommandContext &context)
{
    int status = 0;
    const auto options = parseFolderOptions(context, status);
    if (!options)
        return status;
    if (!options->set.isEmpty())
        return set(context, *options);
    if (!options->move.isEmpty())
        return move(context, *options);
    if (options->forgetMove)
        return forget(context, *options);
    return show(context, options->settings);
}

constexpr CommandOption folderOptions[] = {
    {QLatin1StringView("--set"), QLatin1StringView("DIR"), QLatin1StringView("choose DIR as the Tavern folder, where the game and everything Tavern keeps for it live")},
    {QLatin1StringView("--move"), QLatin1StringView("DIR"), QLatin1StringView("move the Tavern folder to DIR, without downloading the game again")},
    {QLatin1StringView("--allow-little-room"), {}, QLatin1StringView("--set: choose the folder even if the download needs more room than is free")},
    {QLatin1StringView("--replace"), {},
     QLatin1StringView("--set: start over with DIR while the chosen folder is missing (a game not in DIR is downloaded again)")},
    {QLatin1StringView("--forget-move"), {},
     QLatin1StringView("stop waiting for an unfinished move whose disk is not connected; what it left stays where it is")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file (default $XDG_CONFIG_HOME/tavern/settings.json)")},
};

constexpr ExtraCommand commands[] = {
    {QLatin1StringView("folder"), QLatin1StringView("Where Tavern keeps the game: show, choose or move the Tavern folder"), runFolder,
     folderOptions},
};

struct CommandNeeds {
    const char *name;
    quint8 needs;
};

constexpr CommandNeeds commandNeeds[] = {
    {"install", NeedGame | NeedStore}, {"verify", NeedGame | NeedStore}, {"status", NeedGame}, {"launch", NeedGame | NeedHome},
    {"selftest", NeedGame},             {"logout", NeedGame},            {"store", NeedStore},
    {"net-log", NeedHome},
};

} // namespace

std::span<const ExtraCommand> folderCommands()
{
    return commands;
}

PreparedArguments prepareArguments(const QStringList &arguments)
{
    PreparedArguments prepared;
    prepared.arguments = arguments;
    qsizetype commandAt = -1;
    for (qsizetype i = 0; i < arguments.size(); ++i)
        if (!arguments.at(i).startsWith(QLatin1Char('-'))) {
            commandAt = i;
            break;
        }
    if (commandAt < 0 || arguments.contains(QLatin1String("--help")) || arguments.contains(QLatin1String("-h")))
        return prepared;
    const QString command = arguments.at(commandAt);
    quint8 needs = 0;
    for (const CommandNeeds &entry : commandNeeds)
        if (command == QLatin1String(entry.name))
            needs = entry.needs;
    if (needs == 0)
        return prepared;

    Overrides overrides;
    QStringList kept;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        QString *taken = argument == QLatin1String("--settings") ? &overrides.settingsPath
                       : argument == QLatin1String("--folder")   ? &overrides.folder
                                                                 : nullptr;
        if (taken) {
            if (i + 1 >= arguments.size() || arguments.at(i + 1).isEmpty() || arguments.at(i + 1).startsWith(QLatin1String("--"))) {
                prepared.error = QStringLiteral("'%1' needs a value").arg(argument);
                prepared.kind = QStringLiteral("usage");
                return prepared;
            }
            *taken = arguments.at(++i);
            continue;
        }
        if (i + 1 < arguments.size()) {
            if (argument == QLatin1String("--game-dir"))
                overrides.gameDirectory = arguments.at(i + 1);
            else if (argument == QLatin1String("--home"))
                overrides.gameHome = arguments.at(i + 1);
            else if (argument == QLatin1String("--store"))
                overrides.store = arguments.at(i + 1);
        }
        kept.append(argument);
    }
    prepared.arguments = kept;
    if (!overrides.folder.isEmpty()) {
        // For this one run: checked as a choice would be (the room is the
        // installer's to report).
        const FolderCheck check = checkFolder(overrides.folder, CheckContext{});
        if (!check.ok() && check.refusal != Finding::NoRoom) {
            prepared.error = QStringLiteral("--folder: %1").arg(sentenceOf(check.refusal, shownPath(check.asked), shownPath(check.real)));
            prepared.kind = nameOf(check.refusal);
            return prepared;
        }
    }
    const Layout layout = resolve(overrides, needs);
    prepared.notice = layout.problem;
    switch (layout.source) {
    case Source::Explicit:
        return prepared;
    case Source::Folder:
    case Source::Custom:
        break;
    case Source::NotChosen:
        prepared.error = notChosenMessage(findEarlierInstall());
        prepared.kind = QStringLiteral("no-folder");
        return prepared;
    case Source::Unreadable:
        prepared.error = layout.problem;
        prepared.kind = QStringLiteral("settings");
        return prepared;
    case Source::Moving:
        prepared.error = layout.problem;
        prepared.kind = QStringLiteral("moving");
        return prepared;
    }
    if ((needs & NeedGame) && overrides.gameDirectory.isEmpty())
        prepared.arguments << QStringLiteral("--game-dir") << layout.places.gameDirectory;
    if ((needs & NeedHome) && overrides.gameHome.isEmpty())
        prepared.arguments << QStringLiteral("--home") << layout.places.gameHome;
    if ((needs & NeedStore) && overrides.store.isEmpty())
        prepared.arguments << QStringLiteral("--store") << layout.places.store;
    return prepared;
}

} // namespace tavern::locations
