#pragma once

// Which addresses the login view may show, and which address ends the login.
// Written for task 35 from card doc-7 ("Karta: logowanie Battle.net i
// token"): fact 1 (the start address), fact 2 (the callback scheme) and
// fact 7 (an unlinked Google identity ends on
// account.battle.net/creation/flow/linking and never returns a token).
//
// The view shows the login site itself and the identity providers its
// buttons lead to (the form offers Google, Apple, Facebook, Xbox,
// PlayStation, Nintendo, Steam and Discord; seen in an offscreen render of
// the real form, task 35 report). Everything else in the main frame is
// refused and offered to the system browser instead, so a link on the page
// cannot turn the login window into a general browser. Frames inside a
// page (captchas, provider widgets) may load any https address: they cannot
// navigate the window and the page needs them.

#include <QString>
#include <QStringList>
#include <QUrl>

namespace tavern::login {

// The callback scheme of the login start address (doc-7 fact 1, ref=...).
inline constexpr const char *callbackScheme = "blizzard-hearthstone";
// The game's other name for itself. Not a confirmed callback (doc-7 open
// question); the view still stops a navigation to it so the address never
// leaves Tavern, and src/game refuses its token.
inline constexpr const char *aliasCallbackScheme = "wtcg";

struct LoginPolicy {
    // Where every login starts.
    QUrl loginUrl;
    // The login site: a host is allowed if it is one of these or ends with
    // "." and one of these.
    QStringList siteDomains;
    // The identity providers the site's buttons navigate to; matched the same
    // way.
    QStringList identityProviderDomains;
    // The account site and its paths that leave the login for good.
    QString accountHost;
    QString linkingPathPrefix;
    QString creationPathPrefix;
    // Only https in the main frame. Off only in the tests, whose fake site
    // runs on plain http on the loopback interface.
    bool requireHttps = true;
};

// The policy for the real Battle.net login.
LoginPolicy battleNetPolicy();

enum class Verdict {
    Allow,
    // The address the login returns to: stop it and take the token.
    Callback,
    // The account site's linking flow (doc-7 fact 7): no token will come.
    LinkingDeadEnd,
    // The account site's sign-up flow: the login was left for account
    // creation.
    CreationDeadEnd,
    // Anything else: not shown in the login view.
    Blocked,
};

Verdict classify(const LoginPolicy &policy, const QUrl &url, bool mainFrame);

// blizzard-hearthstone:// or wtcg://, in any case.
bool isCallbackScheme(const QUrl &url);
bool isCallbackScheme(QStringView scheme);

// The address as it may appear in a log or on screen: scheme, host and port,
// and for ordinary pages the path; never the query or the fragment, and for
// a callback nothing after the authority.
QString describeForLog(const QUrl &url);

// The host, for a sentence on screen ("evil.example was not opened").
QString displayHost(const QUrl &url);

} // namespace tavern::login
