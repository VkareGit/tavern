// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Asking whether a newer Tavern is out, once on request (`tavern version
// --check`), now and then for the window (ReleaseWatch), or by hand: the
// window's "Check for Tavern updates" (ReleaseWatch::checkByHand) and
// `tavern self-check` (checkByHandNow), under the same rules
// (checkrecord.h: a good answer counts as the day's check, and within a
// minute of the last check its answer is given again without asking).
//
// The request is one GET of the latest release (tavernrelease.h) through
// the download layer (src/net: timeouts, a size cap, no redirect from https
// to http). It carries no cookie, no login and nothing that names the
// person or the install. Measured (tests/releasecheck theRequestNamesNobody,
// Qt 6.12): Host, Connection, Cache-Control and Pragma, a fixed
// "Accept-Language: en" (not the system's languages), "Accept-Encoding: identity",
// and "User-Agent: Tavern/X.Y.Z", which GitHub requires
// (https://docs.github.com/en/rest/using-the-rest-api/getting-started-with-the-rest-api#user-agent).
// The API is reached over https only; plain http is accepted for a loopback
// host, where the tests' local server answers (tests/net/testserver.h).
//
// The window's rules (the project's own, for a Tavern that runs from an
// AppImage or is a system package): nothing is asked in the
// first startDelay after start() or while the window is busy installing or
// checking files; then at most once a day, with a longer wait after
// failures (checkrecord.h). A failure is only logged (category
// tavern.releasecheck): the window shows nothing and nothing waits for it.

#include "checkrecord.h"
#include "request.h"
#include "result.h"
#include "tavernrelease.h"

#include <QDateTime>
#include <QObject>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace tavern::net {
class Downloader;
struct Outcome;
} // namespace tavern::net

namespace tavern::releasecheck {

// This program's version (src/engine/version.h).
ReleaseVersion runningVersion();
// Short timeouts, one retry, the answer's size cap and the User-Agent.
net::Settings checkNetwork();
// https, or http to 127.0.0.1, ::1 or localhost.
bool apiBaseAllowed(const QUrl &base);

struct CheckSettings {
    ProjectAddress project = builtInProject();
    QUrl apiBase = QUrl(QString::fromLatin1(githubApiBase));
    net::Settings network = checkNetwork();
};

// The request for the latest release.
net::Request latestReleaseRequest(const ProjectAddress &project);
// The answer read from a finished request; a failed request is a Network
// error (or TooLarge) naming what went wrong.
Result<LatestRelease> readOutcome(const net::Outcome &outcome, const ProjectAddress &project);

// One check, waiting for its answer (a QCoreApplication must exist).
Result<LatestRelease> checkNow(const CheckSettings &settings);

struct HandCheckOptions {
    CheckSettings check;
    // Empty: defaultRecordPath().
    QString recordPath;
    ReleaseVersion running = runningVersion();
    // Invalid: the wall clock.
    QDateTime now;
};

// One check by hand, waiting for its answer (a QCoreApplication must
// exist): the last answer again when the last check ended less than
// handCheckReuse ago, else a request; the record is read and written as
// the window's would be (checkrecord.h).
HandAnswer checkByHandNow(const HandCheckOptions &options);

class ReleaseWatch : public QObject {
    Q_OBJECT

public:
    struct Options {
        CheckSettings check;
        // Empty: defaultRecordPath().
        QString recordPath;
        ReleaseVersion running = runningVersion();
        // The wall clock, in UTC; tests turn it by hand.
        std::function<QDateTime()> clock;
        // Nothing is asked this soon after start().
        std::chrono::milliseconds startDelay{30'000};
        // How long to wait when the window is busy at the time of a check.
        std::chrono::milliseconds busyDelay{5 * 60'000};
        // The longest the timer sleeps before it looks at the clock again,
        // so a suspend or a changed clock is noticed within this time.
        std::chrono::milliseconds longestSleep{60 * 60'000};
    };

    explicit ReleaseWatch(Options options, QObject *parent = nullptr);
    ~ReleaseWatch() override;

    // Reads the record and says what it knows (offeredChanged()); the first
    // check comes no sooner than startDelay later, and only while enabled.
    void start();
    // Off: no check is asked, a running one is dropped. On: the next one
    // follows the schedule.
    void setEnabled(bool enabled);
    // Asked before every check; true puts it off by busyDelay.
    void setBusy(std::function<bool()> busy) { m_busy = std::move(busy); }

    // The newer version to offer, and its page.
    std::optional<ReleaseVersion> offered() const { return m_offered; }
    QUrl offeredPage() const;
    // "Not now": the offered version is not offered again; a newer one is.
    void dismiss();
    // A check asked for by hand: also while switched off, before start()
    // and while the window is busy. The answer at once when the last check
    // ended less than handCheckReuse ago (nothing is sent) or the address
    // is refused; otherwise nothing, and handCheckFinished() follows. A
    // second call while one runs, or while the daily check's request is
    // under way, sends nothing more: that request's answer is the one given.
    std::optional<HandAnswer> checkByHand();
    // Whether a check by hand waits for its answer.
    bool checkingByHand() const { return m_byHand; }

    const CheckRecord &record() const { return m_record; }
    QString recordPath() const { return m_options.recordPath; }
    bool checking() const { return m_downloader != nullptr; }
    // When the next check is due by the record (invalid before start()).
    QDateTime nextCheck() const;
    // How many checks were started; for the tests.
    int checksStarted() const { return m_started; }

signals:
    void offeredChanged();
    // A check ended (well or not) and the record was written.
    void checkFinished(bool ok);
    // A check by hand that waited for its request ended; follows
    // checkFinished().
    void handCheckFinished(const tavern::releasecheck::HandAnswer &answer);

private:
    QDateTime now() const;
    void schedule();
    void onTimer();
    void begin();
    // Sends the request; false when the address is refused.
    bool send();
    void loadLaterRecord();
    void finish(const net::Outcome &outcome);
    void commit(const CheckRecord &record);
    void updateOffered();

    Options m_options;
    CheckRecord m_record;
    std::optional<ReleaseVersion> m_offered;
    std::function<bool()> m_busy;
    QTimer m_timer;
    net::Downloader *m_downloader = nullptr;
    // When start() ran, on the monotonic clock of the timers.
    std::chrono::steady_clock::time_point m_startedAt{};
    bool m_running = false;
    bool m_enabled = true;
    // Who waits for the request in flight: the schedule, a check by hand,
    // or both.
    bool m_daily = false;
    bool m_byHand = false;
    int m_started = 0;
};

} // namespace tavern::releasecheck
