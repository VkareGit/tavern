// SPDX-License-Identifier: GPL-3.0-or-later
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
    // The hosts under those domains that a log may name (second review
    // R21): the ones the login is known to pass through. Any other host
    // under an allowed domain is logged as "*." and that domain, so text in
    // its first labels never reaches a log.
    QStringList logHosts;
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

// The address as it may appear in a log or in a failure's detail
// (DRAFT-49): nothing free-form from the address. The scheme if it is one
// the login knows (https, http, data, blob, about and the callback schemes),
// else "other"; the host only if the policy names it exactly (a domain of
// the login site or of an identity provider, one of logHosts, the account
// site, or "localhost" of a callback), "*.<domain>" for another host under
// one of those domains (second review R21), else "<other host>"; the port
// as a number; and instead of the path a class
// from a fixed set: none, "/", "linking", "creation" or "path". Never the
// query, the fragment, a path, or the contents of a data: address.
QString describeForLog(const LoginPolicy &policy, const QUrl &url);

// The host, for a sentence on screen ("evil.example was not opened").
QString displayHost(const QUrl &url);

} // namespace tavern::login
