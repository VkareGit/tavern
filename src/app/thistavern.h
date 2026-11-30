// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the window knows of how this Tavern is installed, and the offers
// that follow (src/selfinstall/selfinstall.h does the work):
//
//  - a package: nothing to offer, the system's package manager installs
//    and removes it;
//  - a build of the sources, run from anywhere but /usr: nothing to offer
//    either, it is not installed at all;
//  - the copy installed from an AppImage: Settings offers to remove it;
//  - another AppImage file (downloaded and run): on the first run a step
//    before the folder choice offers to install it; when an older copy is
//    installed, an offer to update that copy, on the first run in the same
//    step and otherwise as a line at the foot of the main page.
//
// The backend owns one, connects it to the engine (RealBackend) or to a
// script (FakeBackend), and reports what happens through report(). The
// window only reads it and calls its invokables.
//
// Written from no outside source: the states are the project's own design.

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <functional>

namespace tavern::app {

class ThisTavern : public QObject {
    Q_OBJECT
    Q_PROPERTY(Kind kind READ kind NOTIFY changed)
    Q_PROPERTY(QString version READ version NOTIFY changed)
    // The file this Tavern runs from, as a person reads it (~ for home).
    Q_PROPERTY(QString runningPath READ runningPath NOTIFY changed)
    // The installed copy, its version, and whether there is one.
    Q_PROPERTY(bool installed READ installed NOTIFY changed)
    Q_PROPERTY(QString installedPath READ installedPath NOTIFY changed)
    Q_PROPERTY(QString installedVersion READ installedVersion NOTIFY changed)
    Q_PROPERTY(Offer offer READ offer NOTIFY changed)
    // Whether the facts are known: false from expectFacts() until they
    // arrive or the wait's bound passes, so the first run shows neither the
    // install step nor the folder choice before it is clear which comes
    // first, and never keeps anyone out for longer than the bound.
    Q_PROPERTY(bool known READ known NOTIFY changed)
    // The first run's step: an offer not answered yet.
    Q_PROPERTY(bool stepVisible READ stepVisible NOTIFY changed)
    // The line at the foot of the main page: an update not answered yet.
    Q_PROPERTY(bool updateNoticeVisible READ updateNoticeVisible NOTIFY changed)
    Q_PROPERTY(Stage stage READ stage NOTIFY changed)
    // What the running (or finished) work is.
    Q_PROPERTY(Work work READ work NOTIFY changed)
    // After an install: whether `tavern` can be typed in a terminal.
    Q_PROPERTY(bool commandAvailable READ commandAvailable NOTIFY changed)
    // A package of Tavern is installed too.
    Q_PROPERTY(bool packageToo READ packageToo NOTIFY changed)
    // Why the last work failed (English, for "Show details").
    Q_PROPERTY(QString failureDetail READ failureDetail NOTIFY changed)
    // Files left as they were because they are not Tavern's (shown paths).
    Q_PROPERTY(QStringList leftAlone READ leftAlone NOTIFY changed)
    // Removing is allowed now (nothing installs, repairs or plays).
    Q_PROPERTY(bool canRemove READ canRemove NOTIFY changed)

public:
    enum class Kind { Package, Source, InstalledCopy, File };
    Q_ENUM(Kind)
    enum class Offer { None, Install, Update };
    Q_ENUM(Offer)
    enum class Stage { Idle, Working, Done, Failed };
    Q_ENUM(Stage)
    enum class Work { Installing, Updating, Removing, RemovingWithGame };
    Q_ENUM(Work)

    // The facts the backend found (or the script sets).
    struct Facts {
        Kind kind = Kind::Package;
        QString version;
        QString runningPath;
        QString installedPath;
        QString installedVersion;
        Offer offer = Offer::None;
        bool commandAvailable = false;
        bool packageToo = false;
        bool operator==(const Facts &) const = default;
    };
    // What a finished piece of work reports.
    struct Result {
        bool ok = false;
        QString failureDetail;
        QStringList leftAlone;
    };

    explicit ThisTavern(QObject *parent = nullptr);

    Kind kind() const { return m_facts.kind; }
    QString version() const { return m_facts.version; }
    QString runningPath() const { return m_facts.runningPath; }
    bool installed() const { return !m_facts.installedPath.isEmpty(); }
    QString installedPath() const { return m_facts.installedPath; }
    QString installedVersion() const { return m_facts.installedVersion; }
    Offer offer() const { return m_facts.offer; }
    bool known() const { return m_known; }
    bool stepVisible() const;
    bool updateNoticeVisible() const;
    Stage stage() const { return m_stage; }
    Work work() const { return m_work; }
    bool commandAvailable() const { return m_facts.commandAvailable; }
    bool packageToo() const { return m_facts.packageToo; }
    QString failureDetail() const { return m_failureDetail; }
    QStringList leftAlone() const { return m_leftAlone; }
    bool canRemove() const { return m_canRemove; }

    // The window's requests. install() installs or updates as the offer
    // says (from Settings, also without an offer when nothing is
    // installed); remove() asks nothing more (the window asked).
    Q_INVOKABLE void install();
    Q_INVOKABLE void remove(bool withGame);
    // "Just run it this time" on the first run's step, "Not now" on the
    // update line: not offered again in this run.
    Q_INVOKABLE void notNow();
    // Leaves a finished or failed state.
    Q_INVOKABLE void dismiss();

    // The backend's side. expectFacts: the facts are being looked for; the
    // window waits for them at most `bound`, then goes on as if nothing
    // were offered (an answer that comes later still counts).
    void expectFacts(std::chrono::milliseconds bound);
    void setFacts(const Facts &facts);
    void setCanRemove(bool can);
    // The work itself: called with the work to do; the backend calls
    // finished() once, at once or later.
    void setWorker(std::function<void(Work)> worker) { m_worker = std::move(worker); }
    void finished(Work work, const Result &result);
    // For the scripts: the whole state at once.
    void setState(Stage stage, Work work, const QString &failureDetail, const QStringList &leftAlone, bool answered);

signals:
    void changed();
    // Tavern was removed from the computer; the window closes.
    void removedFromComputer();

private:
    void start(Work work);

    Facts m_facts;
    bool m_known = true;
    QTimer m_bound;
    Stage m_stage = Stage::Idle;
    Work m_work = Work::Installing;
    QString m_failureDetail;
    QStringList m_leftAlone;
    bool m_answered = false;
    bool m_canRemove = true;
    std::function<void(Work)> m_worker;
};

} // namespace tavern::app
