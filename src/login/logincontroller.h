// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Battle.net login inside Tavern's window: the web view's
// session, what it may show, the end of the login, the fallback through the
// system browser, logging out and switching accounts. Written from
// a login through the real form, recorded in Tavern's web view (the
// address and the names of the fields it carried, never their values), and
// from trials with Google, Apple and an unlinked account;
// the token itself is handled only by src/game (tokenFromCallback,
// writeTokenFile, removeTokenFile).
//
// The QML side is LoginView.qml: it shows a WebEngineView while the state
// is Browsing and hands every navigation, new-window request, load result
// and crash of that view to this object, which decides. The controller
// never sees a password or the page's contents, only addresses.
//
// The session: each login gets a new off-the-record profile (no storage
// name: cookies, cache, local storage and permissions in memory only, a
// download is cancelled) that belongs to the view and dies with it. So
// "switch account" always starts from an empty form, cancelling leaves the
// previous login file as it was, and nothing of the web session reaches the
// disk (tests/login checks the whole HOME and XDG tree after a login).
//
// The token: when the page navigates to blizzard-hearthstone://... (a 302,
// a script, window.open or a link) the navigation is stopped before
// anything loads it and the address goes to tokenFromCallback and
// writeTokenFile for the current GameProfile. No log line, message, detail
// or --json field built here contains any part of a callback's query; the
// only place its field names (never values) are written is the callback
// shape record (callbackshape.h).

#include "appimageentry.h"
#include "callbackchannel.h"
#include "gameprofile.h"
#include "loginpolicy.h"

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QQuickWebEngineProfile>
#include <QString>
#include <QUrl>

#include <optional>

class QProcess;
class QWebEngineLoadingInfo;
class QWebEngineNavigationRequest;
class QWebEngineNewWindowRequest;

namespace tavern::login {

class LoginController : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(Failure failure READ failure NOTIFY changed)
    Q_PROPERTY(QString failureName READ failureName NOTIFY changed)
    // The sentence for the user, in English; the view shows
    // qsTr(message).arg(messageArgument), so the translation lives in the
    // catalogs and follows a language change.
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QString messageArgument READ messageArgument NOTIFY changed)
    // A technical detail in English for a "details" line (an error string,
    // a host, a path); never part of a callback or a token.
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(bool hasProfile READ hasProfile NOTIFY changed)
    // A login Tavern saved for the profile's user, that decrypts for it
    // (src/game savedLogin, the answer `tavern login --status` gives).
    Q_PROPERTY(bool loggedIn READ loggedIn NOTIFY changed)
    Q_PROPERTY(QUrl loginUrl READ loginUrl CONSTANT)
    // Counts the logins started, so the view makes a new WebEngineView (and
    // with it a new session) for each.
    Q_PROPERTY(int session READ session NOTIFY changed)
    // The page shown now, for the address chip: its host and whether the
    // connection is https.
    Q_PROPERTY(QString currentHost READ currentHost NOTIFY pageChanged)
    Q_PROPERTY(bool currentSecure READ currentSecure NOTIFY pageChanged)
    Q_PROPERTY(Notice notice READ notice NOTIFY noticeChanged)
    Q_PROPERTY(QString noticeMessage READ noticeMessage NOTIFY noticeChanged)
    Q_PROPERTY(QString noticeHost READ noticeHost NOTIFY noticeChanged)
    Q_PROPERTY(bool noticeCanOpen READ noticeCanOpen NOTIFY noticeChanged)
    // Which program the desktop hands blizzard-hearthstone:// to (the
    // system-browser fallback only comes back to Tavern if it is Tavern's
    // entry).
    Q_PROPERTY(HandlerStatus systemHandlerStatus READ systemHandlerStatus NOTIFY systemHandlerChanged)
    Q_PROPERTY(QString systemHandler READ systemHandler NOTIFY systemHandlerChanged)
    // For Moved, Blocked and Unwritable: the image the entry names, the
    // file in the way, or what failed (English, for a details line).
    Q_PROPERTY(QString systemHandlerDetail READ systemHandlerDetail NOTIFY systemHandlerChanged)
    // The cosmetic style on Battle.net's page (pagestyle.h); a setting of
    // the window, on by default. Read when a page view is made, so a change
    // reaches the next login.
    Q_PROPERTY(bool pageStyleEnabled READ pageStyleEnabled WRITE setPageStyleEnabled NOTIFY pageStyleChanged)
    // The always-on colour scheme script (pagestyle.h).
    Q_PROPERTY(QString colorSchemeScript READ colorSchemeScript CONSTANT)

public:
    enum class State {
        // Nothing in progress; loggedIn says whether a login is saved.
        Idle,
        // The login page is shown in the window.
        Browsing,
        // The login page was opened in the system browser; the window waits
        // for the callback from `tavern login --callback`.
        WaitingForBrowser,
        // A login ended now and its token is saved.
        LoggedIn,
        // The user stopped the login; the previous login file is untouched.
        Cancelled,
        // The login ended without a token; `failure` says why.
        Failed,
    };
    Q_ENUM(State)

    enum class Failure {
        None,
        // No game profile yet (no game directory to save the token in).
        NoProfile,
        // A page of the login did not load (no network, DNS, TLS).
        NetworkError,
        // The identity is not linked to a Battle.net account (seen with an
        // unlinked Google identity, which ends at the account site's linking
        // flow).
        AccountLinkingRequired,
        // The page left the login to create a new account.
        AccountCreationStarted,
        // The callback came, but without a usable token (src/game refused
        // it: no ST, ST twice, malformed, too large).
        BadCallback,
        // An address in a callback scheme that is not the callback the login
        // asked for (wtcg://, another host).
        UnexpectedCallback,
        // The token could not be written to the game directory.
        SaveFailed,
        // Logging out could not remove the token file.
        LogoutFailed,
        // No browser could be opened for the fallback.
        BrowserUnavailable,
        // The window cannot wait for the browser's callback (another window
        // waits, or there is no runtime directory).
        CallbackChannelUnavailable,
        // The page's process ended (crash, killed, out of memory).
        WebViewEnded,
    };
    Q_ENUM(Failure)

    enum class Notice {
        None,
        // The page tried to show an address outside the login.
        BlockedPage,
        // The page tried to open a new window.
        ExternalWindow,
        // The page asked for a security key (WebAuthn).
        SecurityKey,
        // The page started a download.
        Download,
    };
    Q_ENUM(Notice)

    // Outdated: the desktop still names Tavern's entry from before D-Bus
    // activation (callbackchannel.h earlierLoginDesktopId), which this version no
    // longer installs.
    // Moved: Tavern's entry is the handler, but the files Tavern wrote for an
    // AppImage (appimageentry.h) name another image, or one that is gone.
    // Blocked: the button found a file Tavern did not write where the
    // AppImage's entry or service file belongs, and left it as it is.
    // Unwritable: the button could not write or remove those files.
    // Missing also covers Tavern's entry named as the handler where no
    // such entry exists (an AppImage before the button was pressed).
    enum class HandlerStatus { Unknown, Tavern, Other, Missing, Outdated, Moved, Blocked, Unwritable };
    Q_ENUM(HandlerStatus)

    struct Options {
        LoginPolicy policy = battleNetPolicy();
        // Where `tavern login --callback` finds the waiting window.
        QString callbackSocketPath = tavern::login::callbackSocketPath();
        // Where the callback's shape (field names only) is recorded once;
        // empty: not recorded. Suggested: <Tavern state dir>/login-callback-shape.json.
        QString shapeRecordPath;
        // The desktop entry that handles blizzard-hearthstone:// for Tavern,
        // and the program that asks the desktop which entry does.
        QString handlerDesktopId = QString::fromLatin1(loginDesktopId);
        QString xdgMime = QStringLiteral("xdg-mime");
        // The AppImage the login comes back through (empty: none; the
        // installed copy when there is one, loginAppImage), whether it was
        // started without FUSE (APPIMAGE_EXTRACT_AND_RUN=1, which the
        // entry's Exec then sets too), the data directory its login entry
        // is written to, and the bus told to read its services again
        // (empty: the session bus). See appimageentry.h.
        QString appImage = loginAppImage();
        bool appImageExtractAndRun = qEnvironmentVariable("APPIMAGE_EXTRACT_AND_RUN") == QLatin1String("1");
        QString dataHome = userDataHome();
        QStringList dataDirs = systemDataDirs();
        QString busAddress;
    };

    explicit LoginController(Options options, QObject *parent = nullptr);
    ~LoginController() override;

    // The profile the token is written for. Without one, starting a login
    // fails with NoProfile. Changing it during a login cancels the login.
    void setProfile(std::optional<game::GameProfile> profile);

    State state() const { return m_state; }
    Failure failure() const { return m_failure; }
    QString failureName() const;
    QString message() const;
    QString messageArgument() const;
    QString detail() const { return m_detail; }
    bool hasProfile() const { return m_profile.has_value(); }
    bool loggedIn() const;
    QUrl loginUrl() const { return m_options.policy.loginUrl; }
    int session() const { return m_session; }
    QString currentHost() const { return m_currentHost; }
    bool currentSecure() const { return m_currentSecure; }
    Notice notice() const { return m_notice; }
    QString noticeMessage() const;
    QString noticeHost() const { return m_noticeHost; }
    bool noticeCanOpen() const;
    HandlerStatus systemHandlerStatus() const { return m_handlerStatus; }
    QString systemHandler() const { return m_handler; }
    QString systemHandlerDetail() const { return m_handlerDetail; }
    bool pageStyleEnabled() const { return m_pageStyleEnabled; }
    void setPageStyleEnabled(bool enabled);
    static QString colorSchemeScript();
    // The cosmetic style's script with the window's font family.
    Q_INVOKABLE static QString pageStyleScript(const QString &fontFamily);

    // Every sentence `message` and `noticeMessage` can hold, for the
    // translation test.
    static QStringList allMessages();
    static QString nameOf(Failure failure);
    static QString nameOf(State state);

    // The user's actions.
    Q_INVOKABLE void start();
    // A fresh login while one is saved; the old file is replaced only when
    // the new login succeeds.
    Q_INVOKABLE void switchAccount();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void logOut();
    Q_INVOKABLE void openInSystemBrowser();
    // Back to Idle after LoggedIn, Cancelled or Failed.
    Q_INVOKABLE void acknowledge();
    Q_INVOKABLE void dismissNotice();
    Q_INVOKABLE void openNoticeInBrowser();
    // https://account.battle.net/ in the system browser (the way out of the
    // linking dead end).
    Q_INVOKABLE void openAccountSite();
    Q_INVOKABLE void refreshSystemHandler();
    // Makes Tavern's desktop entry the handler of blizzard-hearthstone://
    // and wtcg:// (xdg-mime default). Only on the user's request: it changes
    // their desktop's settings. A Tavern that runs from an AppImage first
    // writes the entry and its D-Bus service file for the image into the
    // data directory; one that does not removes such files Tavern wrote
    // earlier, so the installed package's own serve again (the copy whose
    // button was pressed last wins, appimageentry.h).
    Q_INVOKABLE void makeTavernSystemHandler();

    // The view's events (LoginView.qml).
    // A new off-the-record profile for the view `owner`; it is deleted once
    // that view has gone.
    Q_INVOKABLE QQuickWebEngineProfile *createWebProfile(QObject *owner);
    // `view` is the WebEngineView the request came from: a callback counts
    // only from the main frame of the view of this session's profile, by a
    // new navigation, not history or a reload; a new
    // window never ends the login, since its request does not say which
    // frame asked for it.
    Q_INVOKABLE void handleNavigation(QWebEngineNavigationRequest *request, QObject *view = nullptr);
    Q_INVOKABLE void handleNewWindow(QWebEngineNewWindowRequest *request);
    Q_INVOKABLE void handleLoading(const QWebEngineLoadingInfo &info);
    Q_INVOKABLE void handleRenderProcessEnded(int terminationStatus, int exitCode);
    Q_INVOKABLE void handleSecurityKeyRequest();

    // The profile of the current session (tests look at its cookies).
    QQuickWebEngineProfile *currentWebProfile() const { return m_webProfile; }

signals:
    void changed();
    void pageChanged();
    void noticeChanged();
    void systemHandlerChanged();
    void pageStyleChanged();
    // The view should show `url` itself (an identity provider the page
    // opened as a popup).
    void loadInView(const QUrl &url);
    // A login ended (LoggedIn, Cancelled or Failed); always queued, never
    // emitted from inside the call that ended it. Exactly one follows each
    // start() or openInSystemBrowser() that is not replaced by another
    // start() first. A failed logOut() also ends with one (Failed,
    // LogoutFailed) although no login was started.
    void finished(tavern::login::LoginController::State state);

private:
    QJsonObject finishWithCallback(QByteArray &encodedUrl, const QString &source);
    void setState(State state, Failure failure = Failure::None, QString detail = {});
    void fail(Failure failure, QString detail);
    void setNotice(Notice notice, const QUrl &url = {});
    void setPage(const QUrl &url);
    void stopWaiting();
    bool openExternally(const QUrl &url);
    void setHandler(HandlerStatus status, const QString &id, const QString &detail);
    // The status `id` (what xdg-mime names) means, with the AppImage's files
    // looked at when it is Tavern's entry.
    HandlerStatus handlerStatusOf(const QString &id, QString *detail) const;

    Options m_options;
    std::optional<game::GameProfile> m_profile;
    State m_state = State::Idle;
    Failure m_failure = Failure::None;
    QString m_detail;
    QString m_argument;
    int m_session = 0;
    QPointer<QQuickWebEngineProfile> m_webProfile;
    QString m_currentHost;
    bool m_currentSecure = false;
    Notice m_notice = Notice::None;
    QUrl m_noticeUrl;
    QString m_noticeHost;
    HandlerStatus m_handlerStatus = HandlerStatus::Unknown;
    QString m_handler;
    QString m_handlerDetail;
    QPointer<QProcess> m_handlerQuery;
    bool m_pageStyleEnabled = true;
    CallbackListener *m_listener = nullptr;
};

} // namespace tavern::login
