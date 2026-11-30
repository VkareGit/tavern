// SPDX-License-Identifier: GPL-3.0-or-later
#include "logincontroller.h"

#include "callbackshape.h"
#include "logincallback.h"
#include "pagestyle.h"
#include "tokenfile.h"
#include "tokenplace.h"

#include <QDesktopServices>
#include <QLoggingCategory>
#include <QProcess>
#include <QQmlEngine>
#include <QQuickWebEngineDownloadRequest>
#include <QQuickWebEngineProfile>
#include <QWebEngineLoadingInfo>
#include <QWebEngineNavigationRequest>
#include <QWebEngineNewWindowRequest>

Q_LOGGING_CATEGORY(lcLogin, "tavern.login")

namespace tavern::login {

namespace {

// net::ERR_ABORTED: the load was stopped, which is what rejecting a
// navigation (the callback, a blocked page) does.
constexpr int chromiumAborted = -3;

// The sentences of `message`. The view translates them with qsTr; the
// catalog src/login/i18n/pl.json has every one (tests/login checks).
const char *const idleLoggedIn = "You are logged in to Battle.net.";
const char *const idleLoggedOut = "Log in with your Battle.net account to play.";
const char *const idleNoProfile = "Tavern does not know where to save the login yet: choose the folder for the game first.";
const char *const browsing = "Log in on the Battle.net page below.";
const char *const waiting = "Finish the login in your browser. Tavern is waiting for it to come back.";
const char *const loggedInNow = "You are logged in. Tavern saved the login for the game.";
const char *const cancelled = "The login was cancelled. Your previous login, if there was one, is unchanged.";
const char *const noProfile = idleNoProfile;
const char *const networkError =
    "The Battle.net page could not be loaded. Check your internet connection and try again.";
const char *const linking =
    "This sign-in is not linked to a Battle.net account yet, so Battle.net will not finish the login. "
    "Link it at account.battle.net in your browser, or log in here with your e-mail and password.";
const char *const creation =
    "The page left the login to create a new account. Create it at account.battle.net in your browser, "
    "then log in here.";
const char *const badCallback = "Battle.net came back without a usable login. Try again.";
const char *const unexpectedCallback =
    "Battle.net came back in a form Tavern does not know, so nothing was saved. Try again.";
const char *const saveFailed =
    "The login could not be saved in the game's folder. Check that you may write there, then try again.";
const char *const logoutFailed =
    "Tavern could not remove the saved login. Check that you may write to the game's folder.";
const char *const browserUnavailable = "No web browser could be opened. Log in here in Tavern instead.";
const char *const channelUnavailable =
    "Tavern cannot wait for the browser: another Tavern window is already waiting for a login.";
const char *const viewEnded = "The login page stopped unexpectedly. Try again.";

const char *const noticeBlocked = "Tavern shows only the Battle.net login here, so %1 was not opened.";
const char *const noticeWindow = "This link opens outside the login: %1.";
const char *const noticeSecurityKey =
    "Security keys do not work inside Tavern. Use the system browser to log in with one.";
const char *const noticeDownload = "Downloads are turned off in the login window.";

QString text(const char *sentence)
{
    return QString::fromUtf8(sentence);
}

} // namespace

LoginController::LoginController(Options options, QObject *parent) : QObject(parent), m_options(std::move(options))
{
    m_listener = new CallbackListener(
        [this](QByteArray &url) {
            if (m_state != State::WaitingForBrowser)
                return QJsonObject{{"state", "failed"}, {"reason", "not-waiting"}};
            return finishWithCallback(url, QStringLiteral("system-browser"));
        },
        this);
    // An image moved or deleted since its entry was written: noticed on
    // start; the view offers the repair when a login waits for the browser.
    const AppImageEntries entries = inspectAppImageEntries(m_options.dataHome, m_options.appImage, m_options.appImageExtractAndRun);
    if (entries.stale())
        qCInfo(lcLogin).noquote() << "the login entry written for an AppImage names" << entries.namedImage
                                  << (m_options.appImage.isEmpty() ? QStringLiteral("(no image runs now)") : QStringLiteral("instead of ") + m_options.appImage);
}

LoginController::~LoginController()
{
    if (m_handlerQuery)
        m_handlerQuery->kill();
}

void LoginController::setProfile(std::optional<game::GameProfile> profile)
{
    if (m_state == State::Browsing || m_state == State::WaitingForBrowser)
        cancel();
    m_profile = std::move(profile);
    emit changed();
}

void LoginController::setPageStyleEnabled(bool enabled)
{
    if (enabled == m_pageStyleEnabled)
        return;
    m_pageStyleEnabled = enabled;
    emit pageStyleChanged();
}

QString LoginController::colorSchemeScript()
{
    return login::colorSchemeScript();
}

QString LoginController::pageStyleScript(const QString &fontFamily)
{
    return login::pageStyleScript(fontFamily);
}

bool LoginController::loggedIn() const
{
    return m_profile && game::savedLogin(m_profile->gameDirectory, m_profile->user.name()).state == game::SavedLoginState::Saved;
}

QString LoginController::nameOf(Failure failure)
{
    switch (failure) {
    case Failure::None: return QStringLiteral("none");
    case Failure::NoProfile: return QStringLiteral("no-profile");
    case Failure::NetworkError: return QStringLiteral("network-error");
    case Failure::AccountLinkingRequired: return QStringLiteral("account-linking-required");
    case Failure::AccountCreationStarted: return QStringLiteral("account-creation-started");
    case Failure::BadCallback: return QStringLiteral("bad-callback");
    case Failure::UnexpectedCallback: return QStringLiteral("unexpected-callback");
    case Failure::SaveFailed: return QStringLiteral("save-failed");
    case Failure::LogoutFailed: return QStringLiteral("logout-failed");
    case Failure::BrowserUnavailable: return QStringLiteral("browser-unavailable");
    case Failure::CallbackChannelUnavailable: return QStringLiteral("callback-channel-unavailable");
    case Failure::WebViewEnded: return QStringLiteral("web-view-ended");
    }
    return QStringLiteral("unknown");
}

QString LoginController::nameOf(State state)
{
    switch (state) {
    case State::Idle: return QStringLiteral("idle");
    case State::Browsing: return QStringLiteral("browsing");
    case State::WaitingForBrowser: return QStringLiteral("waiting-for-browser");
    case State::LoggedIn: return QStringLiteral("logged-in");
    case State::Cancelled: return QStringLiteral("cancelled");
    case State::Failed: return QStringLiteral("failed");
    }
    return QStringLiteral("unknown");
}

QString LoginController::failureName() const
{
    return nameOf(m_failure);
}

QString LoginController::message() const
{
    switch (m_state) {
    case State::Idle:
        return text(!m_profile ? idleNoProfile : loggedIn() ? idleLoggedIn : idleLoggedOut);
    case State::Browsing: return text(browsing);
    case State::WaitingForBrowser: return text(waiting);
    case State::LoggedIn: return text(loggedInNow);
    case State::Cancelled: return text(cancelled);
    case State::Failed: break;
    }
    switch (m_failure) {
    case Failure::None: return {};
    case Failure::NoProfile: return text(noProfile);
    case Failure::NetworkError: return text(networkError);
    case Failure::AccountLinkingRequired: return text(linking);
    case Failure::AccountCreationStarted: return text(creation);
    case Failure::BadCallback: return text(badCallback);
    case Failure::UnexpectedCallback: return text(unexpectedCallback);
    case Failure::SaveFailed: return text(saveFailed);
    case Failure::LogoutFailed: return text(logoutFailed);
    case Failure::BrowserUnavailable: return text(browserUnavailable);
    case Failure::CallbackChannelUnavailable: return text(channelUnavailable);
    case Failure::WebViewEnded: return text(viewEnded);
    }
    return {};
}

QString LoginController::messageArgument() const
{
    return m_argument;
}

QString LoginController::noticeMessage() const
{
    switch (m_notice) {
    case Notice::None: return {};
    case Notice::BlockedPage: return text(noticeBlocked);
    case Notice::ExternalWindow: return text(noticeWindow);
    case Notice::SecurityKey: return text(noticeSecurityKey);
    case Notice::Download: return text(noticeDownload);
    }
    return {};
}

bool LoginController::noticeCanOpen() const
{
    return (m_notice == Notice::BlockedPage || m_notice == Notice::ExternalWindow)
        && m_noticeUrl.scheme() == QLatin1String("https");
}

QStringList LoginController::allMessages()
{
    QStringList all;
    for (const char *sentence :
         {idleLoggedIn, idleLoggedOut, idleNoProfile, browsing, waiting, loggedInNow, cancelled, networkError, linking,
          creation, badCallback, unexpectedCallback, saveFailed, logoutFailed, browserUnavailable, channelUnavailable,
          viewEnded, noticeBlocked, noticeWindow, noticeSecurityKey, noticeDownload})
        all.append(text(sentence));
    return all;
}

void LoginController::setState(State state, Failure failure, QString detail)
{
    const bool ending = state == State::LoggedIn || state == State::Cancelled || state == State::Failed;
    const bool wasActive = m_state == State::Browsing || m_state == State::WaitingForBrowser;
    m_state = state;
    m_failure = failure;
    m_detail = std::move(detail);
    m_argument.clear();
    if (state != State::Browsing)
        setNotice(Notice::None);
    if (state != State::WaitingForBrowser)
        stopWaiting();
    qCInfo(lcLogin).noquote() << "state" << nameOf(state)
                              << (failure == Failure::None ? QString() : QStringLiteral("(%1)").arg(nameOf(failure)));
    emit changed();
    // Queued: never from inside the call that caused it (start() without a
    // profile fails at once), so a caller can connect after calling.
    if (ending && (wasActive || state == State::Failed))
        QMetaObject::invokeMethod(this, [this, state] { emit finished(state); }, Qt::QueuedConnection);
}

void LoginController::fail(Failure failure, QString detail)
{
    setState(State::Failed, failure, std::move(detail));
}

void LoginController::setNotice(Notice notice, const QUrl &url)
{
    if (notice == m_notice && url == m_noticeUrl)
        return;
    m_notice = notice;
    m_noticeUrl = notice == Notice::BlockedPage || notice == Notice::ExternalWindow ? url : QUrl();
    m_noticeHost = m_noticeUrl.isEmpty() ? QString() : displayHost(m_noticeUrl);
    emit noticeChanged();
}

void LoginController::setPage(const QUrl &url)
{
    const QString host = displayHost(url);
    const bool secure = url.scheme() == QLatin1String("https");
    if (host == m_currentHost && secure == m_currentSecure)
        return;
    m_currentHost = host;
    m_currentSecure = secure;
    emit pageChanged();
}

void LoginController::stopWaiting()
{
    if (m_listener && m_listener->isListening())
        m_listener->close();
}

bool LoginController::openExternally(const QUrl &url)
{
    qCInfo(lcLogin).noquote() << "opening in the system browser:" << describeForLog(m_options.policy, url);
    return QDesktopServices::openUrl(url);
}

void LoginController::start()
{
    if (!m_profile) {
        fail(Failure::NoProfile, {});
        return;
    }
    // A new session: the view is recreated for the new number, and its
    // profile with it.
    ++m_session;
    m_currentHost.clear();
    m_currentSecure = false;
    emit pageChanged();
    qCInfo(lcLogin).noquote() << "login started in the window:" << describeForLog(m_options.policy, m_options.policy.loginUrl);
    setState(State::Browsing);
}

void LoginController::switchAccount()
{
    start();
}

void LoginController::cancel()
{
    if (m_state != State::Browsing && m_state != State::WaitingForBrowser)
        return;
    setState(State::Cancelled);
}

void LoginController::acknowledge()
{
    if (m_state == State::LoggedIn || m_state == State::Cancelled || m_state == State::Failed)
        setState(State::Idle);
}

void LoginController::logOut()
{
    if (m_state == State::Browsing || m_state == State::WaitingForBrowser)
        cancel();
    if (!m_profile) {
        fail(Failure::NoProfile, {});
        return;
    }
    const auto removed = game::removeTokenFile(m_profile->gameDirectory, m_profile->user.name());
    if (!removed.ok()) {
        fail(Failure::LogoutFailed, removed.failure().message);
        return;
    }
    if (removed.value())
        qCInfo(lcLogin) << "logged out: the token file is removed";
    else
        qCInfo(lcLogin) << "logged out: there was no saved login";
    setState(State::Idle);
}

void LoginController::openInSystemBrowser()
{
    if (!m_profile) {
        fail(Failure::NoProfile, {});
        return;
    }
    // The fallback replaces a login in the window, if one is shown.
    if (m_state == State::Browsing)
        setState(State::Idle);
    QString error;
    if (!m_listener->listen(m_options.callbackSocketPath, &error)) {
        fail(Failure::CallbackChannelUnavailable, error);
        return;
    }
    setState(State::WaitingForBrowser);
    refreshSystemHandler();
    if (!openExternally(m_options.policy.loginUrl))
        fail(Failure::BrowserUnavailable, {});
}

void LoginController::dismissNotice()
{
    setNotice(Notice::None);
}

void LoginController::openNoticeInBrowser()
{
    if (noticeCanOpen())
        openExternally(m_noticeUrl);
    setNotice(Notice::None);
}

void LoginController::openAccountSite()
{
    openExternally(QUrl(QStringLiteral("https://account.battle.net/")));
}

void LoginController::refreshSystemHandler()
{
    if (m_handlerQuery)
        return;
    auto *process = new QProcess(this);
    m_handlerQuery = process;
    process->setProcessChannelMode(QProcess::SeparateChannels);
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
        const QString id = QString::fromUtf8(process->readAllStandardOutput()).trimmed();
        process->deleteLater();
        QString detail;
        const HandlerStatus result = status == QProcess::NormalExit && code == 0 ? handlerStatusOf(id, &detail) : HandlerStatus::Unknown;
        setHandler(result, result == HandlerStatus::Unknown ? QString() : id, detail);
    });
    connect(process, &QProcess::errorOccurred, this, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            process->deleteLater();
    });
    process->start(m_options.xdgMime,
                   {QStringLiteral("query"), QStringLiteral("default"), QStringLiteral("x-scheme-handler/") + callbackScheme});
}

LoginController::HandlerStatus LoginController::handlerStatusOf(const QString &id, QString *detail) const
{
    if (id.isEmpty())
        return HandlerStatus::Missing;
    if (id == QLatin1String(earlierLoginDesktopId))
        return HandlerStatus::Outdated;
    if (id != m_options.handlerDesktopId)
        return HandlerStatus::Other;
    const AppImageEntries entries = inspectAppImageEntries(m_options.dataHome, m_options.appImage, m_options.appImageExtractAndRun);
    if (entries.stale()) {
        *detail = entries.namedImage;
        return HandlerStatus::Moved;
    }
    // An AppImage before its button was pressed: the entry is named, but
    // only an installed package could provide it.
    if (!m_options.appImage.isEmpty() && !entries.working() && !desktopEntryExists(m_options.dataHome, m_options.dataDirs, id))
        return HandlerStatus::Missing;
    return HandlerStatus::Tavern;
}

void LoginController::setHandler(HandlerStatus status, const QString &id, const QString &detail)
{
    if (status == m_handlerStatus && id == m_handler && detail == m_handlerDetail)
        return;
    m_handlerStatus = status;
    m_handler = id;
    m_handlerDetail = detail;
    emit systemHandlerChanged();
}

void LoginController::makeTavernSystemHandler()
{
    // The entry's files first: the handler is named only once there is an
    // entry that brings the login here.
    EntryChange change;
    if (!m_options.appImage.isEmpty()) {
        change = writeAppImageEntries(m_options.dataHome, m_options.appImage, m_options.appImageExtractAndRun);
    } else if (inspectAppImageEntries(m_options.dataHome, {}, false).anyOurs()) {
        change = removeAppImageEntries(m_options.dataHome);
        // A file of someone else's at the name stays and does not stop the
        // package's entry from being named.
        change.foreignPath.clear();
    } else {
        change.ok = true;
    }
    if (!change.ok) {
        qCWarning(lcLogin).noquote() << "the login entry for the browser was not written:"
                                     << (change.foreignPath.isEmpty() ? change.error : QStringLiteral("not Tavern's: ") + change.foreignPath);
        setHandler(change.foreignPath.isEmpty() ? HandlerStatus::Unwritable : HandlerStatus::Blocked, m_handler,
                   change.foreignPath.isEmpty() ? change.error : change.foreignPath);
        return;
    }
    if (!change.changed.isEmpty())
        reloadBusServices(m_options.busAddress);

    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [this, process] {
        process->deleteLater();
        refreshSystemHandler();
    });
    connect(process, &QProcess::errorOccurred, this, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            process->deleteLater();
    });
    qCInfo(lcLogin).noquote() << "making" << m_options.handlerDesktopId << "the handler of the login callback";
    process->start(m_options.xdgMime, {QStringLiteral("default"), m_options.handlerDesktopId,
                                       QStringLiteral("x-scheme-handler/") + callbackScheme,
                                       QStringLiteral("x-scheme-handler/") + aliasCallbackScheme});
}

QQuickWebEngineProfile *LoginController::createWebProfile(QObject *owner)
{
    // No storage name: off the record. The profile goes when its view has
    // gone, so it outlives the page that uses it (a profile must outlive its
    // pages). It has no QObject parent: Qt WebEngine 6.9 and later warn about
    // a profile made inside a QML object instead of through
    // WebEngineProfilePrototype (whose profiles are shared by storage name,
    // not one fresh off-the-record session per login).
    auto *profile = new QQuickWebEngineProfile();
    QQmlEngine::setObjectOwnership(profile, QQmlEngine::CppOwnership);
    if (owner)
        connect(owner, &QObject::destroyed, profile, &QObject::deleteLater);
    profile->setHttpCacheType(QQuickWebEngineProfile::MemoryHttpCache);
    profile->setPersistentCookiesPolicy(QQuickWebEngineProfile::NoPersistentCookies);
    profile->setPersistentPermissionsPolicy(QQuickWebEngineProfile::PersistentPermissionsPolicy::AskEveryTime);
    profile->setSpellCheckEnabled(false);
    profile->setPushServiceEnabled(false);
    connect(profile, &QQuickWebEngineProfile::downloadRequested, this, [this](QQuickWebEngineDownloadRequest *download) {
        download->cancel();
        qCInfo(lcLogin) << "a download was refused";
        setNotice(Notice::Download);
    });
    if (!profile->isOffTheRecord())
        qCCritical(lcLogin) << "the login profile is not off the record";
    m_webProfile = profile;
    return profile;
}

void LoginController::handleNavigation(QWebEngineNavigationRequest *request, QObject *view)
{
    if (!request)
        return;
    const QUrl url = request->url();
    qCDebug(lcLogin).noquote() << "navigation" << int(request->navigationType())
                               << (request->isMainFrame() ? "main" : "frame") << describeForLog(m_options.policy, url);
    if (m_state != State::Browsing) {
        request->reject();
        return;
    }
    switch (classify(m_options.policy, url, request->isMainFrame())) {
    case Verdict::Allow:
        request->accept();
        return;
    case Verdict::Callback: {
        request->reject();
        // Only the page itself ends the login: a frame inside it (a widget
        // of another site) could otherwise hand in a token of its choice.
        if (!request->isMainFrame()) {
            qCWarning(lcLogin) << "a frame inside the page tried to open the login callback; ignored";
            return;
        }
        // And only the page of this session's view: a view with another
        // profile (or none named) is not the login the user started.
        QQuickWebEngineProfile *profile = view ? view->property("profile").value<QQuickWebEngineProfile *>() : nullptr;
        if (!profile || profile != m_webProfile) {
            qCWarning(lcLogin) << "the login callback came from a view that is not this login's; ignored";
            return;
        }
        // A new navigation of the page: a redirect, a link, a form, a
        // script, or a server's redirect of an address the view loaded
        // (Chromium reports a 302 to the callback with the type of the load
        // it ends: Typed for the start address, measured in tests/login).
        // Not history or a reload, which only repeat an earlier address.
        using Type = QWebEngineNavigationRequest::NavigationType;
        const Type type = request->navigationType();
        if (type == Type::BackForwardNavigation || type == Type::ReloadNavigation) {
            qCWarning(lcLogin) << "the login callback came by navigation type" << int(type) << "; ignored";
            return;
        }
        QByteArray encoded = url.toEncoded();
        finishWithCallback(encoded, QStringLiteral("web-view"));
        return;
    }
    case Verdict::LinkingDeadEnd:
        request->reject();
        qCInfo(lcLogin).noquote() << "the login went to account linking:" << describeForLog(m_options.policy, url);
        fail(Failure::AccountLinkingRequired, describeForLog(m_options.policy, url));
        return;
    case Verdict::CreationDeadEnd:
        request->reject();
        qCInfo(lcLogin).noquote() << "the login went to account creation:" << describeForLog(m_options.policy, url);
        fail(Failure::AccountCreationStarted, describeForLog(m_options.policy, url));
        return;
    case Verdict::Blocked:
        request->reject();
        qCInfo(lcLogin).noquote() << "blocked" << (request->isMainFrame() ? "a page:" : "a frame:")
                                  << describeForLog(m_options.policy, url);
        if (request->isMainFrame())
            setNotice(Notice::BlockedPage, url);
        return;
    }
}

void LoginController::handleNewWindow(QWebEngineNewWindowRequest *request)
{
    // No request is ever accepted, so no second window or view exists.
    if (!request || m_state != State::Browsing)
        return;
    const QUrl url = request->requestedUrl();
    const Verdict verdict = classify(m_options.policy, url, true);
    if (verdict == Verdict::Callback) {
        // A new window's request does not say which frame asked
        // for it, so a frame of another site could hand in a token of its
        // choice this way. The login goes on; the page's own redirect or
        // the system browser ends it.
        qCWarning(lcLogin) << "the page asked for the login callback in a new window; ignored";
        return;
    }
    qCInfo(lcLogin).noquote() << "the page asked for a new window:" << describeForLog(m_options.policy, url);
    // An identity provider opened as a popup goes on in the same view; any
    // other page (the privacy policy, support) is offered to the browser.
    const QString host = url.host();
    bool provider = false;
    if (verdict == Verdict::Allow) {
        for (const QString &domain : m_options.policy.identityProviderDomains)
            if (host.compare(domain, Qt::CaseInsensitive) == 0 || host.endsWith(QLatin1Char('.') + domain, Qt::CaseInsensitive))
                provider = true;
    }
    if (provider) {
        emit loadInView(url);
        return;
    }
    setNotice(Notice::ExternalWindow, url);
}

void LoginController::handleLoading(const QWebEngineLoadingInfo &info)
{
    if (m_state != State::Browsing)
        return;
    const QUrl url = info.url();
    qCDebug(lcLogin).noquote() << "loading" << int(info.status()) << info.errorCode() << describeForLog(m_options.policy, url);
    if (isCallbackScheme(url))
        return;
    switch (info.status()) {
    case QWebEngineLoadingInfo::LoadStartedStatus:
    case QWebEngineLoadingInfo::LoadSucceededStatus:
        // The address chip follows only pages that may be shown; a refused
        // page also starts a load before it is stopped.
        if (classify(m_options.policy, url, true) == Verdict::Allow)
            setPage(url);
        return;
    case QWebEngineLoadingInfo::LoadStoppedStatus:
        return;
    case QWebEngineLoadingInfo::LoadFailedStatus:
        if (info.errorCode() == chromiumAborted)
            return;
        // A failed load of an allowed page; a blocked one never loads.
        if (classify(m_options.policy, url, true) != Verdict::Allow)
            return;
        fail(Failure::NetworkError, QStringLiteral("%1 (%2)").arg(info.errorString(), displayHost(url)));
        return;
    }
}

void LoginController::handleRenderProcessEnded(int terminationStatus, int exitCode)
{
    // 0: NormalTerminationStatus.
    if (m_state != State::Browsing || terminationStatus == 0)
        return;
    fail(Failure::WebViewEnded,
         QStringLiteral("the page's process ended (status %1, exit code %2)").arg(terminationStatus).arg(exitCode));
}

void LoginController::handleSecurityKeyRequest()
{
    if (m_state == State::Browsing)
        setNotice(Notice::SecurityKey);
}

QJsonObject LoginController::finishWithCallback(QByteArray &encodedUrl, const QString &source)
{
    const CallbackShape shape = describeCallback(encodedUrl);
    qCInfo(lcLogin).noquote() << "the login returned through" << source << "to" << shape.scheme + QStringLiteral("://")
                                      + shape.host;
    auto token = game::tokenFromCallback(encodedUrl);
    game::wipe(encodedUrl.data(), static_cast<std::size_t>(encodedUrl.size()));
    encodedUrl.clear();

    QString outcome;
    if (!token.ok()) {
        const game::Failure &failure = token.failure();
        outcome = failure.kind == game::GameError::NotCallback ? nameOf(Failure::UnexpectedCallback)
                                                               : nameOf(Failure::BadCallback);
    } else if (!m_profile) {
        outcome = nameOf(Failure::NoProfile);
    }

    QJsonObject answer;
    if (token.ok() && m_profile) {
        const auto written = game::writeTokenFile(*m_profile, token.value());
        if (written.ok()) {
            outcome = QStringLiteral("token-saved");
            answer.insert(QStringLiteral("state"), nameOf(State::LoggedIn));
        } else {
            outcome = nameOf(Failure::SaveFailed);
            answer.insert(QStringLiteral("detail"), written.failure().message);
        }
    }

    QString recordError;
    if (recordCallbackShape(m_options.shapeRecordPath, callbackShapeRecord(shape, source, outcome), &recordError))
        qCInfo(lcLogin).noquote() << "recorded the callback's shape (field names only) in" << m_options.shapeRecordPath;
    else if (!recordError.isEmpty())
        qCWarning(lcLogin).noquote() << "could not record the callback's shape:" << recordError;

    if (answer.value(QStringLiteral("state")).toString() == nameOf(State::LoggedIn)) {
        qCInfo(lcLogin) << "the token is saved for the game";
        setState(State::LoggedIn);
        return answer;
    }

    answer.insert(QStringLiteral("state"), nameOf(State::Failed));
    answer.insert(QStringLiteral("reason"), outcome);
    if (!token.ok()) {
        const game::Failure &failure = token.failure();
        const QString detail = game::nameOf(failure.kind) + QStringLiteral(": ") + failure.message;
        answer.insert(QStringLiteral("detail"), detail);
        fail(failure.kind == game::GameError::NotCallback ? Failure::UnexpectedCallback : Failure::BadCallback, detail);
    } else if (!m_profile) {
        fail(Failure::NoProfile, {});
    } else {
        fail(Failure::SaveFailed, answer.value(QStringLiteral("detail")).toString());
    }
    return answer;
}

} // namespace tavern::login
