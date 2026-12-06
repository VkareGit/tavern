// SPDX-License-Identifier: GPL-3.0-or-later
#include "installcommands.h"

#include "programdir.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <memory>

#include <fcntl.h>
#include <unistd.h>

#include "gamestatus.h"
#include "installer.h"

namespace tavern::install {

namespace {

// --- options -------------------------------------------------------------------

struct OptionSpec {
    QLatin1StringView name;
    bool takesValue = true;
    bool repeatable = false;
};

struct Options {
    QHash<QString, QStringList> values;
    QString value(const QString &name, const QString &fallback = {}) const
    {
        const auto it = values.constFind(name);
        return it == values.cend() || it->isEmpty() ? fallback : it->front();
    }
    QStringList all(const QString &name) const { return values.value(name); }
    bool has(const QString &name) const { return values.contains(name); }
};

std::optional<Options> parseOptions(const CommandContext &context, QLatin1StringView command, std::span<const OptionSpec> specs,
                                    int &status)
{
    Options options;
    const QStringList &arguments = context.arguments;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        const auto spec = std::find_if(specs.begin(), specs.end(), [&argument](const OptionSpec &s) { return argument == s.name; });
        if (spec == specs.end()) {
            status = commandFailed(context, QStringLiteral("'%1' does not take '%2'; run 'tavern help'").arg(command, argument));
            return std::nullopt;
        }
        if (options.has(argument) && !spec->repeatable) {
            status = commandFailed(context, QStringLiteral("'%1' is given twice").arg(argument));
            return std::nullopt;
        }
        if (!spec->takesValue) {
            options.values[argument];
            continue;
        }
        if (i + 1 >= arguments.size() || arguments.at(i + 1).startsWith(QLatin1String("--"))) {
            status = commandFailed(context, QStringLiteral("'%1' needs a value").arg(argument));
            return std::nullopt;
        }
        options.values[argument].append(arguments.at(++i));
    }
    return options;
}

// --- Ctrl+C and SIGTERM ------------------------------------------------------------
//
// The handler only writes the signal's number as one byte to a pipe and
// keeps errno as it found it: write(2) is async-signal-safe and nothing
// else is done there (signal-safety(7),
// https://man7.org/linux/man-pages/man7/signal-safety.7.html). The event
// loop, which every long step keeps turning, reads the byte through a
// QSocketNotifier and cancels the token, which cancels every request of the
// command (canceltoken.h). SA_RESETHAND puts the default action back as the
// first signal is delivered, so a second one while the first is being
// handled ends the process the default way, which the transaction is built
// to survive (the kill test).

int signalPipe[2] = {-1, -1};

extern "C" void onStopSignal(int signal)
{
    const int saved = errno;
    const char byte = static_cast<char>(signal);
    [[maybe_unused]] const ssize_t written = ::write(signalPipe[1], &byte, 1);
    errno = saved;
}

class StopOnSignal {
public:
    explicit StopOnSignal(CancelToken &token)
    {
        if (::pipe2(signalPipe, O_CLOEXEC | O_NONBLOCK) != 0)
            return;
        m_notifier = std::make_unique<QSocketNotifier>(signalPipe[0], QSocketNotifier::Read);
        QObject::connect(m_notifier.get(), &QSocketNotifier::activated, m_notifier.get(), [this, &token] {
            char buffer[16];
            ssize_t got = 0;
            while ((got = ::read(signalPipe[0], buffer, sizeof buffer)) > 0)
                if (m_signal == 0)
                    m_signal = static_cast<unsigned char>(buffer[0]);
            token.cancel();
        });
        struct sigaction action{};
        action.sa_handler = onStopSignal;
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
        for (int &fd : signalPipe)
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
    }
    StopOnSignal(const StopOnSignal &) = delete;
    StopOnSignal &operator=(const StopOnSignal &) = delete;

    // The first signal that arrived (SIGINT or SIGTERM), 0 if none.
    int signal() const { return m_signal; }

private:
    std::unique_ptr<QSocketNotifier> m_notifier;
    struct sigaction m_oldInt{};
    struct sigaction m_oldTerm{};
    bool m_installed = false;
    int m_signal = 0;
};

// TAVERN_CRASH_AT=<point>[:<n>]: SIGKILL at the n-th visit of the point.
std::function<Status(QStringView)> crashInjection()
{
    const QString spec = qEnvironmentVariable("TAVERN_CRASH_AT");
    if (spec.isEmpty())
        return {};
    const qsizetype colon = spec.indexOf(u':');
    const QString point = colon < 0 ? spec : spec.left(colon);
    const int at = colon < 0 ? 1 : spec.mid(colon + 1).toInt();
    auto count = std::make_shared<int>(0);
    return [point, at, count](QStringView name) -> Status {
        if (name == point && ++*count >= at)
            ::kill(::getpid(), SIGKILL);
        return {};
    };
}

// --- output ----------------------------------------------------------------------

QString humanBytes(double bytes)
{
    static const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    while (bytes >= 1000.0 && unit < 4) {
        bytes /= 1000.0;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(bytes, 0, 'f', unit == 0 ? 0 : 1).arg(QLatin1String(units[unit]));
}

void printJson(QTextStream &out, const QJsonObject &object)
{
    out << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
    out.flush();
}

class Progress {
public:
    explicit Progress(const CommandContext &context) : m_context(context) { m_clock.start(); }

    void operator()(const InstallEvent &event)
    {
        if (!event.tick) {
            if (m_context.json)
                printJson(m_context.out, QJsonObject{{QStringLiteral("event"), QStringLiteral("phase")},
                                                     {QStringLiteral("phase"), nameOf(event.phase)},
                                                     {QStringLiteral("message"), event.message}});
            else {
                m_context.out << nameOf(event.phase) << ": " << event.message << '\n';
                m_context.out.flush();
            }
            return;
        }
        const qint64 now = m_clock.elapsed();
        // A check counts files only while it compares sizes and
        // times; its last tick, like a download's, is always shown.
        const bool checking = event.phase == InstallPhase::Check || event.phase == InstallPhase::Hash;
        const bool finished = event.bytesTotal > 0 ? event.bytesDone >= event.bytesTotal && event.filesDone >= event.filesTotal
                                                   : checking && event.filesTotal > 0 && event.filesDone >= event.filesTotal;
        // In text, a check that has done nothing yet is not worth a line.
        if (!m_context.json && checking && event.filesDone == 0 && event.bytesDone == 0)
            return;
        if (!finished && event.phase == m_lastPhase && now - m_lastPrint < (m_context.json ? 250 : 1000))
            return;
        const qint64 received = event.phase == InstallPhase::Fetch ? event.bytesReceived : event.bytesDone;
        if (m_lastPhase != event.phase) {
            m_lastPhase = event.phase;
            m_windowStart = now;
            m_windowBytes = received;
        }
        const double seconds = double(now - m_windowStart) / 1000.0;
        const double speed = seconds > 0.2 ? double(received - m_windowBytes) / seconds : 0.0;
        if (now - m_windowStart >= 5000) {
            m_windowStart = now;
            m_windowBytes = received;
        }
        m_lastPrint = now;
        if (m_context.json) {
            printJson(m_context.out, QJsonObject{{QStringLiteral("event"), QStringLiteral("progress")},
                                                 {QStringLiteral("phase"), nameOf(event.phase)},
                                                 {QStringLiteral("files"), double(event.filesDone)},
                                                 {QStringLiteral("filesTotal"), double(event.filesTotal)},
                                                 {QStringLiteral("bytes"), double(event.bytesDone)},
                                                 {QStringLiteral("bytesTotal"), double(event.bytesTotal)},
                                                 {QStringLiteral("bytesReceived"), double(received)},
                                                 {QStringLiteral("bytesPerSecond"), qRound64(speed)}});
            return;
        }
        if (event.phase == InstallPhase::Fetch)
            m_context.out << "fetch: " << event.filesDone << '/' << event.filesTotal << " objects, " << humanBytes(double(event.bytesDone))
                          << " of " << humanBytes(double(event.bytesTotal)) << ", " << humanBytes(speed) << "/s\n";
        else if (event.phase == InstallPhase::Check)
            m_context.out << "check: " << event.filesDone << '/' << event.filesTotal << " files by size and time\n";
        else if (event.phase == InstallPhase::Hash)
            m_context.out << "hash: " << event.filesDone << '/' << event.filesTotal << " files, " << humanBytes(double(event.bytesDone))
                          << " of " << humanBytes(double(event.bytesTotal)) << ", " << humanBytes(speed) << "/s\n";
        else
            m_context.out << nameOf(event.phase) << ": " << humanBytes(double(event.bytesDone)) << " of "
                          << humanBytes(double(event.bytesTotal)) << ", " << humanBytes(speed) << "/s\n";
        m_context.out.flush();
    }

private:
    const CommandContext &m_context;
    QElapsedTimer m_clock;
    qint64 m_lastPrint = -100000;
    InstallPhase m_lastPhase = InstallPhase::Done;
    qint64 m_windowStart = 0;
    qint64 m_windowBytes = 0;
};

QJsonObject reportJson(const InstallReport &report)
{
    return QJsonObject{
        {QStringLiteral("gameDir"), report.gameDir},
        {QStringLiteral("version"), report.version},
        {QStringLiteral("buildId"), double(report.buildId)},
        {QStringLiteral("buildConfig"), toHex(report.buildConfig)},
        {QStringLiteral("cdnConfig"), toHex(report.cdnConfig)},
        {QStringLiteral("upToDate"), report.upToDate},
        {QStringLiteral("firstInstall"), report.firstInstall},
        {QStringLiteral("dryRun"), report.dryRun},
        {QStringLiteral("patchServiceAuthenticated"), report.patchServiceAuthenticated},
        {QStringLiteral("files"), double(report.files)},
        {QStringLiteral("bytes"), double(report.bytes)},
        {QStringLiteral("plan"), QJsonObject{{QStringLiteral("files"), double(report.planFiles)},
                                             {QStringLiteral("bytes"), double(report.planBytes)},
                                             {QStringLiteral("downloadObjects"), double(report.planObjects)},
                                             {QStringLiteral("downloadBytes"), double(report.planDownloadBytes)}}},
        {QStringLiteral("sources"), QJsonObject{{QStringLiteral("keptFromStaging"), double(report.keptFromStaging)},
                                                {QStringLiteral("linkedFromLive"), double(report.linkedFromLive)},
                                                {QStringLiteral("copiedLocally"), double(report.copiedLocally)},
                                                {QStringLiteral("fromStore"), double(report.fromStore)},
                                                {QStringLiteral("fetchedFiles"), double(report.fetchedFiles)}}},
        {QStringLiteral("rehashed"), double(report.rehashed)},
        {QStringLiteral("removed"), double(report.removed)},
        {QStringLiteral("carried"), double(report.carried)},
        {QStringLiteral("download"), QJsonObject{{QStringLiteral("objects"), double(report.fetchObjects)},
                                                 {QStringLiteral("bytes"), double(report.fetchBytes)},
                                                 {QStringLiteral("requests"), double(report.requests)},
                                                 {QStringLiteral("bytesReceived"), double(report.bytesReceived)}}},
        {QStringLiteral("unity"), QJsonObject{{QStringLiteral("action"), report.unityAction},
                                              {QStringLiteral("version"), report.unityVersion},
                                              {QStringLiteral("bytesDownloaded"), double(report.unityBytesDownloaded)}}},
        {QStringLiteral("standIns"), QJsonArray::fromStringList(report.standIns)},
        {QStringLiteral("standInDefaults"), QJsonArray::fromStringList(report.standInDefaults)},
        {QStringLiteral("partsSkipped"), report.partsSkipped},
        {QStringLiteral("storeContentBytes"), double(report.storeContentBytes)},
        {QStringLiteral("elapsedMs"), double(report.elapsedMs)},
    };
}

QString reportText(const InstallReport &report)
{
    QString text;
    QTextStream out(&text);
    if (report.dryRun) {
        out << "would install Hearthstone " << report.version << " (build " << report.buildId << ") into " << report.gameDir << ": "
            << report.files << " files, " << report.bytes << " bytes (" << humanBytes(double(report.bytes)) << "); the whole build has "
            << report.planFiles << " files, " << report.planBytes << " bytes, " << report.planObjects << " objects to download, "
            << report.planDownloadBytes << " bytes\n";
        out.flush();
        return text;
    }
    out << (report.upToDate ? "up to date: " : "installed: ") << "Hearthstone " << report.version << " (build " << report.buildId
        << ") in " << report.gameDir << ", " << report.files << " files, " << humanBytes(double(report.bytes)) << '\n';
    if (!report.upToDate) {
        out << "  from the staged tree " << report.keptFromStaging << ", linked from the old tree " << report.linkedFromLive
            << ", copied " << report.copiedLocally << ", from the store " << report.fromStore << ", downloaded "
            << report.fetchedFiles << " (" << report.fetchObjects << " objects, " << humanBytes(double(report.fetchBytes)) << ", "
            << report.requests << " requests, " << humanBytes(double(report.bytesReceived)) << " received)\n";
        out << "  hashed " << report.rehashed << ", removed " << report.removed << ", carried over " << report.carried << '\n';
        if (report.partsSkipped)
            out << "  Tavern's parts skipped: the selection is not launchable\n";
        else
            out << "  Unity " << report.unityVersion << " player " << report.unityAction << ", " << report.standIns.size()
                << " stand-ins\n";
        if (!report.standInDefaults.isEmpty())
            out << "  answered by default (the game imports them, the stand-ins lack them): "
                << report.standInDefaults.join(QLatin1String(", ")) << '\n';
    }
    out << "  " << report.elapsedMs << " ms\n";
    out.flush();
    return text;
}

// The settings both commands share.
std::optional<InstallSettings> commonSettings(const CommandContext &context, const Options &options, int &status)
{
    InstallSettings settings;
    settings.gameDir = options.value(QStringLiteral("--game-dir"));
    if (settings.gameDir.isEmpty()) {
        status = commandFailed(context, QStringLiteral("--game-dir is required"));
        return std::nullopt;
    }
    settings.storeRoot = options.value(QStringLiteral("--store"));
    settings.region = options.value(QStringLiteral("--region"), QStringLiteral("eu"));
    settings.locale = options.value(QStringLiteral("--locale"), QStringLiteral("enUS"));
    settings.only = options.all(QStringLiteral("--only"));
    settings.standInsDir = options.value(QStringLiteral("--stand-ins"), programDirectory() + QLatin1String("/stubs"));
    settings.network.settings.parallel = 8;
    if (options.has(QStringLiteral("--parallel"))) {
        bool ok = false;
        const int parallel = options.value(QStringLiteral("--parallel")).toInt(&ok);
        if (!ok || parallel < 1 || parallel > 32) {
            status = commandFailed(context, QStringLiteral("--parallel takes a number from 1 to 32"));
            return std::nullopt;
        }
        settings.network.settings.parallel = parallel;
    }
    if (options.has(QStringLiteral("--patch-url"))) {
        settings.network.patchService.clear();
        for (const QString &url : options.all(QStringLiteral("--patch-url")))
            settings.network.patchService.append(QUrl(url));
    }
    for (const QString &url : options.all(QStringLiteral("--cdn-url")))
        settings.network.cdnMirrors.append(QUrl(url));
    if (options.has(QStringLiteral("--unity-api"))) {
        settings.unity.apiBase = QUrl(options.value(QStringLiteral("--unity-api")));
        settings.unity.allowHttp = settings.unity.apiBase.scheme() == QLatin1String("http");
    }
    settings.checkpoint = crashInjection();
    return settings;
}

constexpr OptionSpec sharedSpecs[] = {
    {QLatin1StringView("--game-dir")},  {QLatin1StringView("--store")},     {QLatin1StringView("--region")},
    {QLatin1StringView("--locale")},    {QLatin1StringView("--stand-ins")}, {QLatin1StringView("--parallel")},
    {QLatin1StringView("--only"), true, true},       {QLatin1StringView("--patch-url"), true, true},
    {QLatin1StringView("--cdn-url"), true, true},    {QLatin1StringView("--unity-api")},
};

// Exit status 130 (128 + SIGINT, what a shell reports for Ctrl+C) for a
// command stopped on request, by Ctrl+C or SIGTERM alike, so a script can
// tell "stopped" from "failed" (1) by one number.
constexpr int stoppedOnRequest = 130;

// The command was stopped by `signal` (SIGINT, SIGTERM; 0: the token was
// cancelled some other way) before it finished; `state` says what is left.
int stopped(const CommandContext &context, int signal, const QString &state)
{
    const QString by = signal == SIGTERM ? QStringLiteral("SIGTERM") : signal == SIGINT ? QStringLiteral("Ctrl+C") : QString();
    const QString message = QStringLiteral("stopped on request%1; %2").arg(by.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(by), state);
    if (context.json) {
        QJsonObject json{{QStringLiteral("error"), message}, {QStringLiteral("kind"), QStringLiteral("cancelled")},
                         {QStringLiteral("cancelled"), true}};
        if (signal != 0)
            json.insert(QStringLiteral("signal"), signal == SIGTERM ? QStringLiteral("SIGTERM") : QStringLiteral("SIGINT"));
        context.err << QJsonDocument(json).toJson(QJsonDocument::Compact) << '\n';
    } else {
        context.err << "tavern: " << message << '\n';
    }
    context.err.flush();
    return stoppedOnRequest;
}

const QString installLeftAsItWas =
    QStringLiteral("the game directory is as it was, and the next run continues where this one stopped");

QString errorKindName(ErrorKind kind);

// An error with its kind in the JSON object: the launch area's name when
// there is one ("game-running", "stand-ins-outdated"), else the engine's;
// and what to do about it, which only the command line says.
int failedWith(const CommandContext &context, const Error &error, const QString &kind, const QString &action)
{
    QString name = kind;
    if (name.isEmpty())
        name = errorKindName(error.kind);
    QJsonObject json{{QStringLiteral("kind"), name}};
    if (action.isEmpty())
        return commandFailed(context, error.message, json);
    json.insert(QStringLiteral("action"), action);
    return commandFailed(context, error.message + QLatin1String(". ") + action, json);
}

int runInstall(const CommandContext &context)
{
    std::vector<OptionSpec> specs(std::begin(sharedSpecs), std::end(sharedSpecs));
    specs.push_back({QLatin1StringView("--dry-run"), false});
    int status = 0;
    const auto options = parseOptions(context, QLatin1StringView("install"), specs, status);
    if (!options)
        return status;
    auto settings = commonSettings(context, *options, status);
    if (!settings)
        return status;
    settings->dryRun = options->has(QStringLiteral("--dry-run"));
    CancelToken token;
    StopOnSignal stop(token);
    settings->cancel = &token;
    Progress progress(context);
    settings->onEvent = [&progress](const InstallEvent &event) { progress(event); };
    const InstallOutcome outcome = installGame(*settings);
    // A stop that came after the last step is too late to stop anything:
    // the install is complete, and says so.
    if (!outcome.ok() && (outcome.cancelled || token.cancelled()))
        return stopped(context, stop.signal(), installLeftAsItWas);
    if (!outcome.ok())
        return failedWith(context, outcome.error, outcome.errorKind, outcome.action);
    QJsonObject json = reportJson(*outcome.report);
    json.insert(QStringLiteral("event"), QStringLiteral("result"));
    return commandSucceeded(context, json, reportText(*outcome.report));
}

int runVerify(const CommandContext &context)
{
    std::vector<OptionSpec> specs(std::begin(sharedSpecs), std::end(sharedSpecs));
    specs.push_back({QLatin1StringView("--deep"), false});
    specs.push_back({QLatin1StringView("--no-repair"), false});
    int status = 0;
    const auto options = parseOptions(context, QLatin1StringView("verify"), specs, status);
    if (!options)
        return status;
    auto install = commonSettings(context, *options, status);
    if (!install)
        return status;
    VerifySettings settings;
    settings.install = *install;
    settings.deep = options->has(QStringLiteral("--deep"));
    settings.repair = !options->has(QStringLiteral("--no-repair"));
    CancelToken token;
    StopOnSignal stop(token);
    settings.install.cancel = &token;
    Progress progress(context);
    settings.install.onEvent = [&progress](const InstallEvent &event) { progress(event); };
    const VerifyOutcome outcome = verifyGame(settings);
    if (!outcome.ok() && (outcome.cancelled || token.cancelled()))
        return stopped(context, stop.signal(), installLeftAsItWas);
    if (!outcome.ok())
        return failedWith(context, outcome.error, outcome.errorKind, outcome.action);
    const VerifyReport &report = *outcome.report;
    QJsonArray problems;
    for (const FileProblem &problem : report.problems)
        problems.append(QJsonObject{{QStringLiteral("path"), problem.path},
                                    {QStringLiteral("problem"), problem.kind},
                                    {QStringLiteral("origin"), nameOf(problem.origin)}});
    QJsonArray installProblems;
    for (const InstallProblem &problem : report.installProblems)
        installProblems.append(QJsonObject{{QStringLiteral("problem"), problem.kind}, {QStringLiteral("message"), problem.message}});
    QJsonObject json{{QStringLiteral("event"), QStringLiteral("result")},
                     {QStringLiteral("gameDir"), report.gameDir},
                     {QStringLiteral("version"), report.version},
                     {QStringLiteral("deep"), settings.deep},
                     {QStringLiteral("checked"), double(report.checked)},
                     {QStringLiteral("fast"), double(report.fast)},
                     {QStringLiteral("hashed"), double(report.hashed)},
                     {QStringLiteral("hashedBytes"), double(report.hashedBytes)},
                     {QStringLiteral("touched"), double(report.touched)},
                     {QStringLiteral("problems"), problems},
                     {QStringLiteral("installProblems"), installProblems},
                     {QStringLiteral("adopted"), report.adopted},
                     {QStringLiteral("stateRefreshed"), report.stateRefreshed},
                     {QStringLiteral("checkMs"), double(report.checkMs)},
                     {QStringLiteral("elapsedMs"), double(report.elapsedMs)}};
    if (report.repair)
        json.insert(QStringLiteral("repair"), reportJson(*report.repair));
    QString text;
    QTextStream out(&text);
    out << "verified " << report.gameDir << " (Hearthstone " << report.version << "): " << report.checked << " files, " << report.fast
        << " unchanged by size and time, " << report.hashed << " hashed (" << humanBytes(double(report.hashedBytes)) << "), "
        << report.problems.size() + report.installProblems.size() << " problems, " << report.checkMs << " ms\n";
    for (const FileProblem &problem : report.problems)
        out << "  " << problem.kind << '\t' << nameOf(problem.origin) << '\t' << problem.path << '\n';
    for (const InstallProblem &problem : report.installProblems)
        out << "  " << problem.kind << '\t' << problem.message << '\n';
    if (report.repair) {
        out.flush();
        text += QStringLiteral("repaired:\n") + reportText(*report.repair);
    }
    if (report.stateRefreshed)
        out << "  recorded the new times of " << report.touched << " files with unchanged bytes\n";
    out.flush();
    const qsizetype problemCount = report.problems.size() + report.installProblems.size();
    const bool unrepaired = problemCount > 0 && !report.repair;
    if (unrepaired) {
        // The report goes to standard output; the status says a problem
        // remains.
        commandSucceeded(context, json, text);
        context.err << (context.json ? QString() : QStringLiteral("tavern: %1 problems, not repaired (--no-repair)\n").arg(problemCount));
        context.err.flush();
        return 1;
    }
    return commandSucceeded(context, json, text);
}

QString errorKindName(ErrorKind kind)
{
    switch (kind) {
    case ErrorKind::Malformed: return QStringLiteral("malformed");
    case ErrorKind::Unsupported: return QStringLiteral("unsupported");
    case ErrorKind::Mismatch: return QStringLiteral("mismatch");
    case ErrorKind::NotFound: return QStringLiteral("not-found");
    case ErrorKind::Ambiguous: return QStringLiteral("ambiguous");
    case ErrorKind::TooLarge: return QStringLiteral("too-large");
    case ErrorKind::Io: return QStringLiteral("io");
    case ErrorKind::Network: return QStringLiteral("network");
    }
    return QStringLiteral("unknown");
}

int runStatus(const CommandContext &context)
{
    constexpr OptionSpec specs[] = {
        {QLatin1StringView("--game-dir")}, {QLatin1StringView("--region")}, {QLatin1StringView("--locale")},
        {QLatin1StringView("--patch-url"), true, true}, {QLatin1StringView("--offline"), false},
    };
    int status = 0;
    const auto options = parseOptions(context, QLatin1StringView("status"), specs, status);
    if (!options)
        return status;
    StatusSettings settings;
    settings.gameDir = options->value(QStringLiteral("--game-dir"));
    if (settings.gameDir.isEmpty())
        return commandFailed(context, QStringLiteral("--game-dir is required"));
    settings.region = options->value(QStringLiteral("--region"));
    settings.locale = options->value(QStringLiteral("--locale"));
    settings.offline = options->has(QStringLiteral("--offline"));
    settings.loginRecord = game::defaultLoginRecordPath();
    if (options->has(QStringLiteral("--patch-url"))) {
        settings.network.patchService.clear();
        for (const QString &url : options->all(QStringLiteral("--patch-url")))
            settings.network.patchService.append(QUrl(url));
    }
    // The version check waits for the network; Ctrl+C ends it at once.
    CancelToken token;
    StopOnSignal stop(token);
    settings.network.cancel = &token;
    const GameStatusReport report = checkGameStatus(settings);
    // Stopped only if the stop cut the check short; an answer already in
    // is reported as usual.
    if (token.cancelled() && report.versionError)
        return stopped(context, stop.signal(), QStringLiteral("nothing was changed"));

    QJsonObject json{{QStringLiteral("gameDir"), report.gameDir},
                     {QStringLiteral("installed"), report.installed()},
                     {QStringLiteral("region"), report.region},
                     {QStringLiteral("locale"), report.locale},
                     {QStringLiteral("tokenPresent"), report.tokenPresent},
                     {QStringLiteral("loginRefused"), report.loginRefused},
                     {QStringLiteral("interruptedInstall"), report.interruptedInstall},
                     {QStringLiteral("updateAvailable"), report.updateAvailable()}};
    if (!settings.offline)
        json.insert(QStringLiteral("patchServiceAuthenticated"), report.patchServiceAuthenticated);
    QString text;
    QTextStream out(&text);
    out << report.gameDir << ": ";
    if (report.state) {
        json.insert(QStringLiteral("version"), report.state->version);
        json.insert(QStringLiteral("buildId"), double(report.state->buildId));
        json.insert(QStringLiteral("installedRegion"), report.state->region);
        json.insert(QStringLiteral("installedLocale"), report.state->locale);
        out << "Hearthstone " << report.state->version << " (" << report.state->region << ", " << report.state->locale << ")";
    } else if (!report.stateError.isEmpty()) {
        json.insert(QStringLiteral("stateError"), report.stateError);
        out << "the install state cannot be read: " << report.stateError;
    } else {
        out << (report.directoryExists ? "not a Tavern install" : "not installed");
    }
    out << ", token " << (report.tokenPresent ? "present" : "absent") << '\n';
    if (report.lastGameLogin) {
        // Only the verdict and its time: nothing of the game's login log.
        QJsonObject last{{QStringLiteral("result"), game::nameOf(report.lastGameLogin->verdict)},
                         {QStringLiteral("sameLogin"), report.lastGameLogin->login.has_value()
                                                           && report.lastGameLogin->login == game::savedLoginStamp(report.gameDir)}};
        if (report.lastGameLogin->at.isValid())
            last.insert(QStringLiteral("at"), report.lastGameLogin->at.toUTC().toString(Qt::ISODate));
        json.insert(QStringLiteral("lastGameLogin"), last);
    }
    if (report.loginRefused)
        out << "  Battle.net did not accept the saved login when the game last started; log in again in the window\n";
    if (report.interruptedInstall)
        out << "  an interrupted install waits to be resumed\n";
    if (report.lock) {
        json.insert(QStringLiteral("lock"), QJsonObject{{QStringLiteral("purpose"), launch::nameOf(report.lock->purpose)},
                                                        {QStringLiteral("pid"), double(report.lock->pid)},
                                                        {QStringLiteral("command"), report.lock->command},
                                                        {QStringLiteral("since"), report.lock->since},
                                                        {QStringLiteral("gamePid"), double(report.lock->gamePid)}});
        out << "  locked: " << launch::nameOf(report.lock->purpose) << " by " << report.lock->command << " (pid " << report.lock->pid << ")\n";
    }
    if (report.available) {
        json.insert(QStringLiteral("available"), QJsonObject{{QStringLiteral("version"), report.available->versionsName},
                                                             {QStringLiteral("buildId"), double(report.available->buildId)},
                                                             {QStringLiteral("buildConfig"), toHex(report.available->buildConfig)}});
        out << "  newest for " << report.region << ": " << report.available->versionsName
            << (report.updateAvailable() ? ", update available" : report.installed() ? ", up to date" : "") << '\n';
    } else if (report.versionError) {
        json.insert(QStringLiteral("versionError"), QJsonObject{{QStringLiteral("kind"), errorKindName(report.versionError->kind)},
                                                                {QStringLiteral("message"), report.versionError->message}});
        out << "  the newest version is not known: " << report.versionError->message << '\n';
    } else if (report.updateAvailable()) {
        out << "  update due: another region or language is asked for\n";
    }
    if (!settings.offline && !report.patchServiceAuthenticated)
        out << "  the patch service is plain http: the build it names is not proven to be Blizzard's\n";
    out.flush();
    return commandSucceeded(context, json, text);
}

// --folder and --settings are taken out before the command runs
// (src/locations/foldercommands.h); they are listed for help.
constexpr CommandOption statusOptions[] = {
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"), QLatin1StringView("the game directory (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
    {QLatin1StringView("--region"), QLatin1StringView("R"), QLatin1StringView("the region to check (default: the installed one, else eu)")},
    {QLatin1StringView("--locale"), QLatin1StringView("L"), QLatin1StringView("the language wanted (default: the installed one)")},
    {QLatin1StringView("--offline"), {}, QLatin1StringView("only what is on disk; ask no server")},
    {QLatin1StringView("--patch-url"), QLatin1StringView("URL"),
     QLatin1StringView("testing aid: this patch service instead of Blizzard's (repeatable)")},
};

constexpr CommandOption sharedOptions[] = {
    {QLatin1StringView("--game-dir"), QLatin1StringView("DIR"), QLatin1StringView("the game directory (default: the Tavern folder's)")},
    {QLatin1StringView("--store"), QLatin1StringView("DIR"), QLatin1StringView("the download store (default: the Tavern folder's)")},
    {QLatin1StringView("--folder"), QLatin1StringView("DIR"), QLatin1StringView("this Tavern folder instead of the chosen one")},
    {QLatin1StringView("--settings"), QLatin1StringView("FILE"), QLatin1StringView("the settings file that names the Tavern folder")},
    {QLatin1StringView("--region"), QLatin1StringView("R"), QLatin1StringView("eu (default), us, kr or cn")},
    {QLatin1StringView("--locale"), QLatin1StringView("L"), QLatin1StringView("the game's language (default enUS)")},
    {QLatin1StringView("--stand-ins"), QLatin1StringView("DIR"),
     QLatin1StringView("the built stand-ins, stubs/build --out DIR (default: stubs/ next to tavern)")},
    {QLatin1StringView("--parallel"), QLatin1StringView("N"), QLatin1StringView("downloads at once, 1 to 32 (default 8)")},
    {QLatin1StringView("--only"), QLatin1StringView("PREFIX"), QLatin1StringView("testing aid: only the files under PREFIX (repeatable)")},
    {QLatin1StringView("--patch-url"), QLatin1StringView("URL"),
     QLatin1StringView("testing aid: this patch service instead of Blizzard's (repeatable)")},
    {QLatin1StringView("--cdn-url"), QLatin1StringView("URL"), QLatin1StringView("testing aid: this CDN mirror (repeatable)")},
    {QLatin1StringView("--unity-api"), QLatin1StringView("URL"), QLatin1StringView("testing aid: this Unity release API")},
};
constexpr CommandOption installOnly[] = {
    {QLatin1StringView("--dry-run"), {}, QLatin1StringView("ask and plan only; write nothing")},
};
constexpr CommandOption verifyOnly[] = {
    {QLatin1StringView("--deep"), {}, QLatin1StringView("hash every file instead of trusting an unchanged size and time")},
    {QLatin1StringView("--no-repair"), {}, QLatin1StringView("only report; change nothing and take no lock (status 1 on a problem)")},
};

template <std::size_t N, std::size_t M>
constexpr std::array<CommandOption, N + M> joined(const CommandOption (&first)[N], const CommandOption (&second)[M])
{
    std::array<CommandOption, N + M> all{};
    for (std::size_t i = 0; i < N; ++i)
        all[i] = first[i];
    for (std::size_t i = 0; i < M; ++i)
        all[N + i] = second[i];
    return all;
}

constexpr auto installOptions = joined(sharedOptions, installOnly);
constexpr auto verifyOptions = joined(sharedOptions, verifyOnly);

constexpr ExtraCommand commands[] = {
    {QLatin1StringView("install"), QLatin1StringView("Install or update the game"), runInstall, installOptions},
    {QLatin1StringView("verify"), QLatin1StringView("Check an install and repair what is wrong"), runVerify, verifyOptions},
    {QLatin1StringView("status"), QLatin1StringView("What is installed, and whether Blizzard has a newer version"), runStatus,
     statusOptions},
};

} // namespace

std::span<const ExtraCommand> installCommands()
{
    return commands;
}

} // namespace tavern::install
