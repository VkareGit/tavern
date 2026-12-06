// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A Backend that does no work: it plays a script of state changes, so the
// tests and the screenshot harness can put the window through every state
// (and every failure) in a few hundred milliseconds, with nothing on disk and
// no network.
//
// A script is a JSON object from a handler name to a list of steps. "start"
// runs on begin(); the others run when the window asks for that action:
// "install" (also for an update), "verify", "cancelInstall", "logIn",
// "cancelLogIn", "logOut", "play", "stop". Each handler runs on its own track,
// so a login can go on while an install is running, as with the engine.
//
// A step waits "after" milliseconds (default 0) after the previous one, then
// does any of:
//   "set":   {"install": "Installing", "login": "LoggedIn", "game": "Running",
//             "installedVersion": "...", "availableVersion": "...",
//             "bytesDone": n, "bytesTotal": n, "filesDone": n, "filesTotal": n,
//             "bytesPerSecond": n, "progressStage": "Checking",
//             "loginRefused": true}
//            (enum values by their C++ names; loginRefused: the game
//            refused the saved login when it last started)
//   "ramp":  {"ms": n, "ticks": n, "bytesDone": n, "filesDone": n}
//            moves the progress from where it is to these values in equal
//            ticks over ms milliseconds; the next step follows the last tick
//   "error": {"kind": "Network", "message": "..."}
//   "stop":  ["install", ...]   ends those tracks, as a cancel would
//   "settings": {"values": {"region": "us", "graphicsQuality": "Medium", ...},
//                "unreadable": "why the file could not be read",
//                "failWrites": "why every write fails from now on" ("" stops)}
//            "values" and "unreadable" load settings as the backend's start
//            would (over the current values); "failWrites" simulates a full
//            or read-only disk.
//   "folder": {"firstRun": true, "current": "~/...", "proposed": "~/...",
//              "purpose": "Choose", "candidate": "~/...", "real": "...",
//              "checking": false, "finding": "NoRoom", "warning": "LittleRoom",
//              "freeBytes": n, "neededBytes": n, "downloadBytes": n,
//              "holdsGame": false, "found": true, "foundFolder": "~/...",
//              "foundVersion": "...", "foundLogin": true, "moving": true,
//              "moveCopies": true, "moveStage": "Copying", "moveDone": n,
//              "moveTotal": n, "failure": "io", "failureDetail": "...",
//              "moved": false, "pendingMove": true, "pendingWaitingFor": "...",
//              "pendingLeftBehind": "...", "pendingDetail": "...",
//              "missing": true, "missingDetail": "..."}
//            the Tavern folder's whole state (folderstate.h), every field not
//            given at its default (a chosen folder, nothing looked at)
//   "thisTavern": {"kind": "File", "version": "0.2.0", "runningPath": "~/...",
//                  "installedPath": "~/...", "installedVersion": "0.1.0",
//                  "offer": "Update", "commandAvailable": true,
//                  "packageToo": false, "canRemove": true, "stage": "Done",
//                  "work": "Install", "failureDetail": "...",
//                  "leftAlone": ["~/..."], "answered": false}
//            how this Tavern is installed (thistavern.h), every field not
//            given at its default (a package, nothing offered or running);
//            with "finish": true or false instead, the running install or
//            removal ends that way, with the facts given; {"expect": ms}
//            alone: the facts are being looked for, and the window waits
//            for them at most ms milliseconds (ThisTavern::expectFacts)
//   "tavernUpdate": {"stage": "Working", "step": "Downloading", "version": "0.2.0",
//                    "bytesDone": n, "bytesTotal": n, "bytesPerSecond": n,
//                    "kind": "checksum", "detail": "..."}
//            updating Tavern itself (tavernupdate.h): the whole state when
//            "stage" is given, else the step and the progress given; with
//            "finish": "Done", "Failed" or "Cancelled" instead, the running
//            update ends that way (Done notes the call "restartTavern")
//   "tavernRelease": {"checks": true, "newer": "0.2.0"}
//            what the window knows of a newer Tavern: whether this one looks
//            (false: a build of the sources) and the version to offer ("" or
//            missing: none); each field not given at its default
//   "tavernCheck": {"state": "Newer", "version": "0.2.0"}
//            the check by hand ("Check for Tavern updates", backend.h
//            tavernCheck): its state ({} or no "state": Idle) and, for
//            Newer, the version that is out
//   "gameLogs": {"netLog": "Off", "folder": "~/..."}
//            the detailed network log switch's state (backend.h netLog:
//            Unknown, Off, On, Foreign) and where the logs are; each field
//            not given at its default (Unknown, no folder)
//
// Switching the detailed network log runs the handler "netLogOn" or
// "netLogOff" (and the switch follows at once, as the real one does);
// opening the folder of the logs runs "openLogs".
//
// Installing or updating Tavern runs the handler "selfInstall", removing it
// "selfRemove" (calls() then also lists "selfRemoveWithGame" when the game
// goes too). Updating it to a newer release runs "tavernUpdate", its Cancel
// "cancelTavernUpdate". "Check for Tavern updates" runs "checkTavern".
//
// The folder's requests run the handlers "checkFolder", "chooseFolder",
// "keepFound", "moveFolder", "cancelMove", "forgetMove", "findMissing" and
// "replaceMissing".
//
// Settings live in memory: a write succeeds unless failWrites is set, and
// writtenSettings() lists every write, in order.
//
// Every script is checked when it is loaded, so a typo fails the test that
// loads it instead of silently doing nothing.
//
// With a login provider (setLoginProvider; the screenshots use the real
// login view on a fake login site) "Log in" runs the provider instead of
// the "logIn" handler, as RealBackend does: LoggingIn until it finishes,
// then LoggedIn only when it ended LoggedIn.

#include "backend.h"
#include "loginprovider.h"
#include "version.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QTimer>

#include <map>
#include <memory>

namespace tavern::app {

class FakeBackend final : public Backend {
    Q_OBJECT

public:
    explicit FakeBackend(QObject *parent = nullptr);
    ~FakeBackend() override;

    // Each returns an empty string, or what is wrong with the input (nothing
    // is changed then).
    QString load(const QJsonObject &script);
    QString loadFile(const QString &path);
    // One step at once, without a timer; the screenshots set states this way.
    QString apply(const QJsonObject &step);

    // Runs the "start" handler.
    void begin();
    // The handlers the window triggered, in order; what the tests assert on.
    QStringList calls() const { return m_calls; }
    QList<SettingsValues> writtenSettings() const { return m_written; }
    // The addresses the window asked to open, and the versions "Not now"
    // was pressed for, in order.
    QList<QUrl> openedAddresses() const { return m_opened; }
    QStringList dismissedReleases() const { return m_dismissedReleases; }
    QString tavernVersion() const override { return QString::fromLatin1(tavern::version); }
    void setLoginProvider(std::unique_ptr<LoginProvider> provider);
    LoginProvider *loginProvider() const { return m_login.get(); }
    bool loginAvailable() const override { return !m_login || m_login->available(); }
    QUrl loginComponent() const override { return m_login ? m_login->component() : QUrl(); }
    QObject *loginController() const override { return m_login ? m_login->controller() : nullptr; }

    // The locales the game names (src/game knownLocales(), from its
    // Assembly-CSharp.dll); kept as data here because the window area does
    // not link the game area. The real backend passes the game's own list.
    static QStringList gameLocales();
    // True when no track has a step left.
    bool idle() const;

    static QString check(const QJsonObject &script);

protected:
    void startInstall() override;
    void startVerify() override;
    void cancelInstall() override;
    void logIn() override;
    void cancelLogIn() override;
    void logOut() override;
    void play() override;
    void stop() override;
    void writeSettings(const SettingsValues &values) override;
    void openAddress(const QUrl &url) override;
    void tavernReleaseDismissed(const QString &version) override;
    void startTavernCheck() override;
    void changeNetLog(bool on) override;
    void showLogsFolder() override;
    void checkFolder(const QString &path, FolderState::Purpose purpose) override;
    void chooseFolder(const QString &path) override;
    void keepEarlierInstall() override;
    void moveFolder(const QString &path) override;
    void cancelFolderMove() override;
    void forgetFolderMove() override;
    void findMissingFolder(const QString &path) override;
    void replaceMissingFolder(const QString &path) override;

private:
    struct Track {
        QJsonArray steps;
        qsizetype next = 0;
        QTimer timer;
    };

    static QString checkStep(const QJsonValue &value);
    static QString checkSet(const QJsonObject &set);
    static QString checkSettings(const QJsonObject &settings);
    void applySettings(const QJsonObject &settings);
    void applyFolder(const QJsonObject &fields);
    static QString checkThisTavern(const QJsonValue &field);
    void applyThisTavern(const QJsonObject &fields);
    void applyTavernUpdate(const QJsonObject &fields);
    void call(const QString &handler);
    void startTrack(const QString &name);
    void stopTrack(const QString &name);
    void schedule(Track &track);
    void runNext(const QString &name);
    void execute(const QJsonObject &step, Track *track);
    void applySet(const QJsonObject &set);

    QJsonObject m_script;
    std::map<QString, std::unique_ptr<Track>> m_tracks;
    QStringList m_calls;
    QList<SettingsValues> m_written;
    QList<QUrl> m_opened;
    QStringList m_dismissedReleases;
    QString m_writeFailure;
    std::unique_ptr<LoginProvider> m_login;
};

} // namespace tavern::app
