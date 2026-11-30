// SPDX-License-Identifier: GPL-3.0-or-later
#include "loginpolicy.h"

namespace tavern::login {

LoginPolicy battleNetPolicy()
{
    LoginPolicy policy;
    // Exactly as the game's launcher opens it (seen in a recorded login).
    policy.loginUrl = QUrl::fromEncoded("https://battle.net/login/?ref=blizzard-hearthstone://localhost:0/&app=wtcg",
                                        QUrl::StrictMode);
    // A recorded login went battle.net -> eu.battle.net -> identity.battle.net; the
    // privacy and support links of the form point at blizzard.com.
    policy.siteDomains = {QStringLiteral("battle.net"), QStringLiteral("blizzard.com")};
    // The sign-in buttons of the form (offscreen render). Each
    // provider's own sign-in hosts: Google accounts.google.com; Apple
    // appleid.apple.com and idmsa.apple.com; Facebook www.facebook.com;
    // Xbox login.live.com, login.microsoftonline.com and *.xboxlive.com;
    // PlayStation *.account.sony.com and *.playstation.com; Nintendo
    // accounts.nintendo.com; Steam steamcommunity.com and *.steampowered.com;
    // Discord discord.com.
    policy.identityProviderDomains = {
        QStringLiteral("google.com"),        QStringLiteral("apple.com"),
        QStringLiteral("facebook.com"),      QStringLiteral("live.com"),
        QStringLiteral("microsoftonline.com"), QStringLiteral("microsoft.com"),
        QStringLiteral("xboxlive.com"),      QStringLiteral("sony.com"),
        QStringLiteral("playstation.com"),   QStringLiteral("nintendo.com"),
        QStringLiteral("steamcommunity.com"), QStringLiteral("steampowered.com"),
        QStringLiteral("discord.com"),
    };
    // The hosts named above, which a log may show by name.
    policy.logHosts = {
        QStringLiteral("eu.battle.net"),        QStringLiteral("us.battle.net"),
        QStringLiteral("kr.battle.net"),        QStringLiteral("identity.battle.net"),
        QStringLiteral("accounts.google.com"),  QStringLiteral("appleid.apple.com"),
        QStringLiteral("idmsa.apple.com"),      QStringLiteral("www.facebook.com"),
        QStringLiteral("login.live.com"),       QStringLiteral("login.microsoftonline.com"),
        QStringLiteral("accounts.nintendo.com"),
    };
    // Where an unlinked identity ends (seen with an unlinked Google identity).
    policy.accountHost = QStringLiteral("account.battle.net");
    policy.linkingPathPrefix = QStringLiteral("/creation/flow/linking");
    policy.creationPathPrefix = QStringLiteral("/creation/");
    return policy;
}

namespace {

bool hostMatches(const QString &host, const QStringList &domains)
{
    for (const QString &domain : domains) {
        if (host.compare(domain, Qt::CaseInsensitive) == 0)
            return true;
        if (host.size() > domain.size() && host.endsWith(domain, Qt::CaseInsensitive)
            && host.at(host.size() - domain.size() - 1) == QLatin1Char('.'))
            return true;
    }
    return false;
}

// The domain of `domains` that `host` is or is under; empty if none.
QString matchedDomain(const QString &host, const QStringList &domains)
{
    for (const QString &domain : domains)
        if (hostMatches(host, {domain}))
            return domain.toLower();
    return {};
}

bool webScheme(const LoginPolicy &policy, const QString &scheme)
{
    if (scheme == QLatin1String("https"))
        return true;
    return !policy.requireHttps && scheme == QLatin1String("http");
}

} // namespace

bool isCallbackScheme(QStringView scheme)
{
    return scheme.compare(QLatin1String(callbackScheme), Qt::CaseInsensitive) == 0
        || scheme.compare(QLatin1String(aliasCallbackScheme), Qt::CaseInsensitive) == 0;
}

bool isCallbackScheme(const QUrl &url)
{
    return isCallbackScheme(QStringView(url.scheme()));
}

Verdict classify(const LoginPolicy &policy, const QUrl &url, bool mainFrame)
{
    if (isCallbackScheme(url))
        return Verdict::Callback;
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("about") && (url.path() == QLatin1String("blank") || url.path() == QLatin1String("srcdoc")))
        return Verdict::Allow;
    if (!mainFrame) {
        // Inner frames: any https page (a captcha, a provider's widget), and
        // the inline kinds a page builds itself.
        if (scheme == QLatin1String("https") || webScheme(policy, scheme) || scheme == QLatin1String("data")
            || scheme == QLatin1String("blob"))
            return Verdict::Allow;
        return Verdict::Blocked;
    }
    if (!webScheme(policy, scheme) || url.host().isEmpty())
        return Verdict::Blocked;
    const QString host = url.host();
    if (!policy.accountHost.isEmpty() && host.compare(policy.accountHost, Qt::CaseInsensitive) == 0) {
        const QString path = url.path();
        if (!policy.linkingPathPrefix.isEmpty() && path.startsWith(policy.linkingPathPrefix, Qt::CaseInsensitive))
            return Verdict::LinkingDeadEnd;
        if (!policy.creationPathPrefix.isEmpty() && path.startsWith(policy.creationPathPrefix, Qt::CaseInsensitive))
            return Verdict::CreationDeadEnd;
    }
    if (hostMatches(host, policy.siteDomains) || hostMatches(host, policy.identityProviderDomains))
        return Verdict::Allow;
    return Verdict::Blocked;
}

QString describeForLog(const LoginPolicy &policy, const QUrl &url)
{
    const QString scheme = url.scheme().toLower();
    static const QStringList knownSchemes = {QStringLiteral("https"), QStringLiteral("http"), QStringLiteral("data"),
                                             QStringLiteral("blob"),  QStringLiteral("about"), QString::fromLatin1(callbackScheme),
                                             QString::fromLatin1(aliasCallbackScheme)};
    QString text = knownSchemes.contains(scheme) ? scheme : QStringLiteral("other");
    if (scheme == QLatin1String("data") || scheme == QLatin1String("blob") || scheme == QLatin1String("about"))
        return text + QLatin1Char(':');
    text += QStringLiteral("://");
    const QString host = url.host();
    const bool callback = isCallbackScheme(url);
    // A host by name only when the policy names it exactly; under an
    // allowed domain otherwise only that domain (the
    // first labels of a host are free text).
    QString shown = QStringLiteral("<other host>");
    if (callback) {
        if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0)
            shown = QStringLiteral("localhost");
    } else {
        const QStringList exact = policy.siteDomains + policy.identityProviderDomains + policy.logHosts
                                  + (policy.accountHost.isEmpty() ? QStringList() : QStringList{policy.accountHost});
        bool named = false;
        for (const QString &one : exact)
            if (host.compare(one, Qt::CaseInsensitive) == 0)
                named = true;
        if (named) {
            shown = host.toLower();
        } else {
            QString domain = matchedDomain(host, policy.siteDomains);
            if (domain.isEmpty())
                domain = matchedDomain(host, policy.identityProviderDomains);
            if (!domain.isEmpty())
                shown = QStringLiteral("*.") + domain;
        }
    }
    text += host.isEmpty() ? QString() : shown;
    if (url.port() >= 0)
        text += QLatin1Char(':') + QString::number(url.port());
    if (callback)
        return text;
    const QString path = url.path();
    if (path.isEmpty())
        return text;
    if (path == QLatin1String("/"))
        return text + QLatin1Char('/');
    const bool account = !policy.accountHost.isEmpty() && host.compare(policy.accountHost, Qt::CaseInsensitive) == 0;
    if (account && !policy.linkingPathPrefix.isEmpty() && path.startsWith(policy.linkingPathPrefix, Qt::CaseInsensitive))
        return text + QStringLiteral(" (linking path)");
    if (account && !policy.creationPathPrefix.isEmpty() && path.startsWith(policy.creationPathPrefix, Qt::CaseInsensitive))
        return text + QStringLiteral(" (creation path)");
    return text + QStringLiteral(" (path)");
}

QString displayHost(const QUrl &url)
{
    if (url.host().isEmpty())
        return url.scheme().toLower() + QLatin1Char(':');
    return url.host();
}

} // namespace tavern::login
