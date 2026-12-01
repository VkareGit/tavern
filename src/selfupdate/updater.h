// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Tavern updating itself: the one engine behind the window's "Update
// Tavern" button and `tavern self-update`.
//
// The steps, each only after the one before it succeeded:
//
//  1. How this Tavern is installed (selfinstall::inspect) decides what an
//     update can do (Mode below). Nothing runs while the game runs, is
//     installed or repaired: the game directory's lock
//     (src/launch/installlock.h) is taken for the whole update, and the
//     window's own "busy" answer is asked first.
//  2. One GET of the latest release (releasecheck), with its list of files
//     (releaseassets.h). Only a release strictly newer than this Tavern
//     (and than an installed copy that is newer still) is taken: never a
//     downgrade, never the same version again; a draft or a pre-release is
//     never offered.
//  3. SHA256SUMS to memory, then the AppImage to
//     <work>/Tavern-<version>-x86_64.AppImage.part (mode 0600), both of
//     the exact size the release names. Every address, the redirects
//     included, must pass releaseassets.h addressAllowed.
//  4. The file's SHA-256 against the line for exactly its name, and its
//     first bytes against an AppImage's. Only then is it renamed without
//     ".part" and made executable.
//  5. Mode Replace: the new file is run as `<file> self-install --json`,
//     so it installs itself by its own rules (a later version may install
//     differently); afterwards the installed copy must be that version.
//     Mode Beside: the new file is put next to the running one under its
//     release name, the running file stays. The downloaded file is removed
//     from the work directory either way.
//
// Stopped half way (cancel(), Ctrl+C, the network gone, the process
// killed): nothing was put in place, the running Tavern and the installed
// copy are as they were, and the partial file is removed (or, after a
// kill, removed by the next update, which starts over: the work directory
// holds nothing but the files of one update). After step 5 has started
// cancel() is refused: self-install is itself safe to kill
// (selfinstall.h), but stopping it would gain nothing.
//
// What it never touches: the Tavern folder, the game, the login and the
// settings; the install writes only what selfinstall.h lists.
//
// Written from the sources named in releaseassets.h and selfinstall.h;
// the steps and their order are the project's own design.

#include "releaseassets.h"
#include "request.h"
#include "selfinstall.h"
#include "tavernrelease.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace tavern::net {
class Downloader;
struct Outcome;
} // namespace tavern::net

namespace tavern::selfupdate {

// What an update does for a Tavern installed this way.
enum class Mode {
    // The copy installed from an AppImage (run from it, or from another
    // file while it is installed): replaced by the new version.
    Replace,
    // An AppImage file run without installing it: the new file goes next
    // to it, which stays.
    Beside,
    // A system package: the package manager installs the new one.
    Package,
    // Built from the sources: building the new one updates it.
    Source,
};
QString nameOf(Mode mode);
Mode modeOf(const selfinstall::Status &status);

enum class Step { Checking, Downloading, Verifying, Installing };
QString nameOf(Step step);

// The download layer's settings for the files: one at a time, retries and
// resuming as the installer has them, the image's size limit, the
// User-Agent the release check sends (releasewatch.h) and nothing else
// about the person.
net::Settings downloadNetwork();

struct UpdateSettings {
    Origins origins;
    net::Settings network = downloadNetwork();
    selfinstall::Places places;
    selfinstall::Running running;
    // Where the download is kept until it is proven; empty:
    // <cacheHome>/tavern/self-update.
    QString workDirectory;
    // Asked before anything else: empty, or why not now (in English).
    std::function<QString()> busy;
    // The game directory whose lock is held during the update; empty, or
    // one whose parent does not exist: no lock.
    QString gameDirectory;
    // The longest the new Tavern's self-install may take.
    std::chrono::milliseconds installTimeout{5 * 60'000};
};

struct Outcome {
    enum class End {
        // The new version is in place (program says where).
        Updated,
        // Nothing newer to take.
        UpToDate,
        // A newer version is out, and this Tavern cannot put it in place
        // itself (a package, a build of the sources).
        Manual,
        Failed,
        Cancelled,
    };
    End end = End::Failed;
    Mode mode = Mode::Source;
    // For a failure: busy, network, release, address, too-large, no-space,
    // checksum, not-appimage, io, install.
    QString kind;
    // One plain sentence for a person.
    QString sentence;
    // What exactly happened, for "Show details" and the log.
    QString detail;
    QString from;
    QString to;
    // The newest release's page (empty when it was never learnt).
    QUrl page;
    // The Tavern to start from now on (Updated).
    QString program;
    // The new Tavern's own notes from its install.
    QStringList notes;

    bool ok() const { return end != End::Failed && end != End::Cancelled; }
    QJsonObject toJson() const;
};
QString nameOf(Outcome::End end);

class Updater : public QObject {
    Q_OBJECT

public:
    explicit Updater(UpdateSettings settings, QObject *parent = nullptr);
    ~Updater() override;

    // Starts the update; finished() follows once, never from inside
    // start().
    void start();
    // Stops it before the install step; false when it is too late (or it
    // has finished). finished() follows with End::Cancelled.
    bool cancel();
    Step step() const { return m_step; }
    bool running() const { return m_running; }
    Mode mode() const { return m_mode; }
    // The version being downloaded, once known.
    QString target() const { return m_files ? m_files->version.text() : QString(); }
    QString workDirectory() const { return m_work; }

signals:
    void stepChanged(tavern::selfupdate::Step step);
    // The AppImage's bytes so far, its size and the speed over the last
    // few seconds (0 until known).
    void progress(qint64 done, qint64 total, qint64 bytesPerSecond);
    void finished(const tavern::selfupdate::Outcome &outcome);

private:
    class ImageSink;

    void begin();
    void setStep(Step step);
    void askRelease();
    void onRelease(const net::Outcome &outcome);
    void onSums(const net::Outcome &outcome);
    void onImage(const net::Outcome &outcome);
    void onProgress(qint64 received, qint64 total);
    void verify();
    void install();
    void onInstalled(int exitCode, QProcess::ExitStatus status);
    void placeBeside();
    void fail(const QString &kind, const QString &detail);
    void end(Outcome outcome);
    QString imagePath() const;
    void clearWork();

    UpdateSettings m_settings;
    QString m_work;
    Mode m_mode = Mode::Source;
    selfinstall::Status m_status;
    Step m_step = Step::Checking;
    bool m_running = false;
    bool m_ended = false;
    std::optional<ReleaseFiles> m_files;
    QByteArray m_expected;
    std::shared_ptr<ImageSink> m_sink;
    net::Downloader *m_downloader = nullptr;
    QProcess *m_process = nullptr;
    struct Lock;
    std::unique_ptr<Lock> m_lock;
    // The speed: bytes at the start of the window, and when it began.
    QElapsedTimer m_clock;
    qint64 m_windowStart = 0;
    qint64 m_windowBytes = 0;
    qint64 m_speed = 0;
};

} // namespace tavern::selfupdate

Q_DECLARE_METATYPE(tavern::selfupdate::Outcome)
