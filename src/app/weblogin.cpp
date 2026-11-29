// SPDX-License-Identifier: GPL-3.0-or-later
#include "weblogin.h"

#include <QMetaEnum>
#include <QMetaObject>
#include <QVariant>

namespace tavern::app {

WebLogin::WebLogin(login::LoginBridge &bridge, const login::BridgeOptions &options, QObject *parent)
    : LoginProvider(parent), m_bridge(bridge), m_controller(bridge.createController(options, this))
{
    // By name, as everything else that crosses the bridge.
    connect(m_controller, SIGNAL(changed()), this, SLOT(controllerChanged()));
    m_successPause.setSingleShot(true);
    m_successPause.setInterval(successPauseMs);
    connect(&m_successPause, &QTimer::timeout, this, [this] { invoke("acknowledge"); });
}

WebLogin::~WebLogin()
{
    // The controller is a child; it goes with this object, after the view
    // that used it (the window is destroyed before the backend).
    if (m_controller)
        disconnect(m_controller, nullptr, this, nullptr);
}

QUrl WebLogin::component() const
{
    return m_bridge.viewUrl();
}

void WebLogin::setProfile(const std::optional<game::GameProfile> &profile)
{
    if (m_controller)
        m_bridge.setProfile(m_controller, profile);
}

void WebLogin::setPageStyle(bool enabled)
{
    if (m_controller)
        m_controller->setProperty("pageStyleEnabled", enabled);
}

int WebLogin::stateValue(const char *name) const
{
    const QMetaObject *meta = m_controller->metaObject();
    const int index = meta->indexOfEnumerator("State");
    return index < 0 ? -1 : meta->enumerator(index).keyToValue(name);
}

void WebLogin::invoke(const char *method)
{
    if (m_controller)
        QMetaObject::invokeMethod(m_controller, method, Qt::DirectConnection);
}

void WebLogin::start()
{
    m_active = true;
    m_ending = false;
    m_last.reset();
    m_successPause.stop();
    invoke("start");
}

void WebLogin::cancel()
{
    if (!m_active)
        return;
    m_successPause.stop();
    invoke("cancel");
    // Whatever the login was doing (also showing a failure or "Logged in"),
    // it is over now.
    invoke("acknowledge");
    if (m_active && !m_ending)
        end(m_last.value_or(LoginOutcome{LoginOutcome::End::Cancelled, {}, false}));
}

void WebLogin::controllerChanged()
{
    if (!m_active || m_ending || !m_controller)
        return;
    const int state = m_controller->property("state").toInt();
    if (state == stateValue("LoggedIn")) {
        m_last = LoginOutcome{LoginOutcome::End::LoggedIn, {}, false};
        m_successPause.start();
    } else if (state == stateValue("Cancelled")) {
        m_last = LoginOutcome{LoginOutcome::End::Cancelled, {}, false};
        // Queued: the controller is still inside the call that cancelled.
        QMetaObject::invokeMethod(this, [this] { invoke("acknowledge"); }, Qt::QueuedConnection);
    } else if (state == stateValue("Failed")) {
        const QString name = m_controller->property("failureName").toString();
        const QString detail = m_controller->property("detail").toString();
        m_last = LoginOutcome{LoginOutcome::End::Failed, detail.isEmpty() ? name : name + QStringLiteral(": ") + detail, true};
    } else if (state == stateValue("Browsing") || state == stateValue("WaitingForBrowser")) {
        // "Try again" or the system browser after a failure: the same login
        // goes on.
        m_last.reset();
        m_successPause.stop();
    } else if (state == stateValue("Idle")) {
        // Not at once: the system browser fallback passes through Idle on
        // its way from Browsing to WaitingForBrowser within one call. Idle
        // that is still there after the call is the end.
        QMetaObject::invokeMethod(
            this,
            [this] {
                if (m_active && !m_ending && m_controller && m_controller->property("state").toInt() == stateValue("Idle"))
                    end(m_last.value_or(LoginOutcome{LoginOutcome::End::Cancelled, {}, false}));
            },
            Qt::QueuedConnection);
    }
}

void WebLogin::end(LoginOutcome outcome)
{
    m_ending = true;
    m_successPause.stop();
    // Queued: never from inside the controller's own signal, whose view the
    // window is about to take down when the login ends.
    QMetaObject::invokeMethod(
        this,
        [this, outcome] {
            m_active = false;
            m_ending = false;
            m_last.reset();
            emit finished(outcome);
        },
        Qt::QueuedConnection);
}

} // namespace tavern::app
