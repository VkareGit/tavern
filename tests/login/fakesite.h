// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A fake Battle.net login site for tests/login, on 127.0.0.1 only. Chromium
// resolves every *.localhost name to the loopback address, so one server
// plays several hosts: battle.localhost (the login site),
// account.battle.localhost (the account site with its linking dead end),
// idp.localhost (an identity provider) and evil.localhost (a host the view
// must never load). The Host header of every request is recorded, so a test
// can prove a refused host was never asked for anything.
//
// Each path is one way a login can end; see fakesite.cpp. Tokens are made up
// for each run and never belong to an account.

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QTcpServer>

namespace tavern::test {

struct SiteHit {
    QByteArray host;
    QByteArray path;
    QByteArray cookie;
};

class FakeSite : public QObject {
    Q_OBJECT

public:
    explicit FakeSite(QObject *parent = nullptr);

    bool start();
    quint16 port() const { return m_server.serverPort(); }
    // http://<host>.localhost:<port><path>
    QString url(const QString &host, const QString &path) const;

    // The callback address each variant sends, and the token it carries
    // (percent-decoded), made fresh for every FakeSite.
    QByteArray callbackFor(const QByteArray &variant) const { return m_callbacks.value(variant); }
    QByteArray tokenFor(const QByteArray &variant) const { return m_tokens.value(variant); }
    // Every token spelling this site can send, for the output checks.
    QList<QByteArray> allTokenSpellings() const;

    // What /next answers: any variant below, or "slow" (no answer until the
    // site is destroyed: a page that keeps loading) or "drop" (the
    // connection is closed without an answer: a failed load). Lets one
    // controller, whose start address is fixed, show every state.
    void setNext(const QByteArray &variant) { m_next = variant; }

    const QList<SiteHit> &hits() const { return m_hits; }
    bool sawHost(const QByteArray &host) const;
    void clearHits() { m_hits.clear(); }

private:
    void serve();
    QByteArray respond(const QByteArray &host, const QByteArray &path);

    QTcpServer m_server;
    QList<SiteHit> m_hits;
    QHash<QByteArray, QByteArray> m_callbacks;
    QHash<QByteArray, QByteArray> m_tokens;
    int m_sequenceStep = 0;
    QByteArray m_next = "form";
};

} // namespace tavern::test
