// SPDX-License-Identifier: GPL-3.0-or-later
// `tavern self-update` (selfupdatecommands.h). Ctrl+C is handled as
// `tavern install` handles it (src/install/installcommands.cpp): the
// signal handler only writes a byte to a pipe (signal-safety(7),
// https://man7.org/linux/man-pages/man7/signal-safety.7.html), the event
// loop reads it and cancels the update.
#include "selfupdatecommands.h"

#include "resolver.h"
#include "updater.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

namespace tavern::selfupdate {

namespace {

constexpr int stoppedOnRequest = 130;
constexpr int updateByHand = 3;

int signalPipe[2] = {-1, -1};

extern "C" void onSelfUpdateStopSignal(int signal)
{
    const int saved = errno;
    const char byte = static_cast<char>(signal);
    [[maybe_unused]] const ssize_t written = ::write(signalPipe[1], &byte, 1);
    errno = saved;
}

// Ctrl+C and SIGTERM cancel the update while the command runs; a second
// one ends the process the default way (SA_RESETHAND), which leaves the
// running Tavern as it is too (updater.h).
class StopOnSignal {
public:
    explicit StopOnSignal(Updater &updater)
    {
        if (::pipe2(signalPipe, O_CLOEXEC | O_NONBLOCK) != 0)
            return;
        m_notifier = std::make_unique<QSocketNotifier>(signalPipe[0], QSocketNotifier::Read);
        QObject::connect(m_notifier.get(), &QSocketNotifier::activated, m_notifier.get(), [this, &updater] {
            char buffer[16];
            ssize_t got = 0;
            while ((got = ::read(signalPipe[0], buffer, sizeof buffer)) > 0)
                if (m_signal == 0)
                    m_signal = static_cast<unsigned char>(buffer[0]);
            updater.cancel();
        });
        struct sigaction action{};
        action.sa_handler = onSelfUpdateStopSignal;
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
    int signal() const { return m_signal; }

private:
    std::unique_ptr<QSocketNotifier> m_notifier;
    struct sigaction m_oldInt{};
    struct sigaction m_oldTerm{};
    bool m_installed = false;
    int m_signal = 0;
};

void printJson(QTextStream &out, const QJsonObject &object)
{
    out << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
    out.flush();
}

QString megabytes(double bytes)
{
    return QStringLiteral("%1 MB").arg(bytes / 1e6, 0, 'f', 1);
}

int usage(const CommandContext &context, const QString &message)
{
    return commandFailed(context, message, QJsonObject{{QStringLiteral("kind"), QStringLiteral("usage")}});
}

QString stepMessage(Step step, const Updater &updater)
{
    switch (step) {
    case Step::Checking: return QStringLiteral("asking GitHub for the newest release");
    case Step::Downloading: return QStringLiteral("downloading Tavern %1 to %2").arg(updater.target(), updater.workDirectory());
    case Step::Verifying: return QStringLiteral("checking the file against the release's SHA256SUMS");
    case Step::Installing:
        return updater.mode() == Mode::Beside ? QStringLiteral("saving it next to this AppImage")
                                              : QStringLiteral("the new Tavern installs itself");
    }
    return {};
}

// The game directory whose lock the update holds: the Tavern folder's, as
// `tavern self-uninstall` finds it (src/selfinstall/gameremoval.cpp). A
// move in progress refuses the update; settings that cannot be read leave
// it without a lock (they name no game it could disturb).
QString gameDirectory(QString *refusal)
{
    const locations::Layout layout = locations::resolve({});
    switch (layout.source) {
    case locations::Source::Moving:
        *refusal = QStringLiteral("another Tavern is moving the Tavern folder; update Tavern once the move has finished");
        return {};
    case locations::Source::Folder:
    case locations::Source::Custom:
    case locations::Source::Explicit:
        return layout.places.gameDirectory;
    case locations::Source::NotChosen:
    case locations::Source::Unreadable:
        break;
    }
    return {};
}

int runSelfUpdate(const CommandContext &context)
{
    UpdateSettings settings;
    const QStringList &arguments = context.arguments;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        const bool valued = i + 1 < arguments.size() && !arguments.at(i + 1).startsWith(u'-');
        if (argument == QLatin1String("--api-url") && valued) {
            settings.origins.apiBase = QUrl(arguments.at(++i), QUrl::StrictMode);
            if (!settings.origins.apiBase.isValid() || (settings.origins.apiBase.scheme() != u"https" && !isLoopbackHttp(settings.origins.apiBase)))
                return usage(context, QStringLiteral("'--api-url' must be an https address, or http to this machine"));
        } else if (argument == QLatin1String("--repository-url") && valued) {
            const QUrl url(arguments.at(++i), QUrl::StrictMode);
            const QStringList parts = url.path().split(u'/');
            if (!url.isValid() || (url.scheme() != u"https" && !isLoopbackHttp(url)) || parts.size() != 3 || !parts.at(0).isEmpty()
                || parts.at(1).isEmpty() || parts.at(2).isEmpty() || url.hasQuery() || url.hasFragment() || !url.userInfo().isEmpty())
                return usage(context, QStringLiteral("'--repository-url' must be https://HOST/ACCOUNT/REPO, or http to this machine"));
            settings.origins.project = releasecheck::ProjectAddress{url, parts.at(1), parts.at(2)};
        } else {
            return usage(context, QStringLiteral("'self-update' does not take '%1'; run 'tavern help'").arg(argument));
        }
    }
    settings.origins.loopbackHttp = isLoopbackHttp(settings.origins.apiBase) || isLoopbackHttp(settings.origins.project.page);
    settings.places = selfinstall::Places::fromEnvironment();
    settings.running = selfinstall::Running::fromProcess();
    QString refusal;
    settings.gameDirectory = gameDirectory(&refusal);
    if (!refusal.isEmpty())
        settings.busy = [refusal] { return refusal; };

    Updater updater(settings);
    StopOnSignal stop(updater);
    QEventLoop loop;
    Outcome result;
    QElapsedTimer printed;
    printed.start();
    qint64 lastPrint = -100000;
    QObject::connect(&updater, &Updater::stepChanged, &loop, [&](Step step) {
        const QString message = stepMessage(step, updater);
        if (context.json)
            printJson(context.out, QJsonObject{{QStringLiteral("event"), QStringLiteral("phase")},
                                               {QStringLiteral("phase"), nameOf(step)},
                                               {QStringLiteral("message"), message}});
        else {
            context.out << nameOf(step) << ": " << message << '\n';
            context.out.flush();
        }
    });
    QObject::connect(&updater, &Updater::progress, &loop, [&](qint64 done, qint64 total, qint64 speed) {
        const qint64 now = printed.elapsed();
        if (done < total && now - lastPrint < (context.json ? 250 : 1000))
            return;
        lastPrint = now;
        if (context.json)
            printJson(context.out, QJsonObject{{QStringLiteral("event"), QStringLiteral("progress")},
                                               {QStringLiteral("phase"), QStringLiteral("download")},
                                               {QStringLiteral("bytes"), double(done)},
                                               {QStringLiteral("bytesTotal"), double(total)},
                                               {QStringLiteral("bytesPerSecond"), double(speed)}});
        else {
            context.out << "download: " << megabytes(double(done)) << " of " << megabytes(double(total)) << ", "
                        << megabytes(double(speed)) << "/s\n";
            context.out.flush();
        }
    });
    QObject::connect(&updater, &Updater::finished, &loop, [&](const Outcome &outcome) {
        result = outcome;
        loop.quit();
    });
    updater.start();
    loop.exec();

    if (result.end == Outcome::End::Cancelled) {
        const int signal = stop.signal();
        const QString by = signal == SIGTERM ? QStringLiteral(" (SIGTERM)") : signal == SIGINT ? QStringLiteral(" (Ctrl+C)") : QString();
        const QString message = QStringLiteral("stopped on request%1; this Tavern was not changed, and the next run starts the download again").arg(by);
        if (context.json) {
            QJsonObject json{{QStringLiteral("error"), message}, {QStringLiteral("kind"), QStringLiteral("cancelled")},
                             {QStringLiteral("cancelled"), true}};
            context.err << QJsonDocument(json).toJson(QJsonDocument::Compact) << '\n';
        } else {
            context.err << "tavern: " << message << '\n';
        }
        context.err.flush();
        return stoppedOnRequest;
    }
    if (result.end == Outcome::End::Failed) {
        QJsonObject details = result.toJson();
        details.remove(QStringLiteral("sentence"));
        return commandFailed(context, result.detail.isEmpty() ? result.sentence : result.sentence + QStringLiteral(" (") + result.detail + u')',
                             details);
    }
    QJsonObject json = result.toJson();
    json.insert(QStringLiteral("event"), QStringLiteral("result"));
    QString text = result.sentence + u'\n';
    for (const QString &note : std::as_const(result.notes))
        text += note + u'\n';
    if (result.end == Outcome::End::Manual && !result.page.isEmpty())
        text += QStringLiteral("release page: %1\n").arg(result.page.toString());
    if (result.end == Outcome::End::Updated && result.mode == Mode::Replace)
        text += QStringLiteral("the next time Tavern starts, it is %1\n").arg(result.to);
    commandSucceeded(context, json, text);
    return result.end == Outcome::End::Manual ? updateByHand : 0;
}

constexpr CommandOption updateOptions[] = {
    {QLatin1StringView("--json"), {},
     QLatin1StringView("one JSON object per line as it goes (phase and progress events) and the result last")},
    {QLatin1StringView("--api-url"), QLatin1StringView("URL"), QLatin1StringView("testing aid: this release API instead of GitHub's")},
    {QLatin1StringView("--repository-url"), QLatin1StringView("URL"),
     QLatin1StringView("testing aid: this repository's releases instead of Tavern's own")},
};

constexpr ExtraCommand commands[] = {
    {QLatin1StringView("self-update"),
     QLatin1StringView("Update this Tavern to the newest release: download it, check it against the release's SHA-256 sums and let it "
                       "install itself (from a package or a build of the sources it only says what to do); exit 0 done or newest, "
                       "3 update it by hand, 1 failed, 130 stopped"),
     runSelfUpdate, updateOptions},
};

} // namespace

std::span<const ExtraCommand> selfUpdateCommands()
{
    return commands;
}

} // namespace tavern::selfupdate
