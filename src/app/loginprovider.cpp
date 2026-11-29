// SPDX-License-Identifier: GPL-3.0-or-later
#include "loginprovider.h"

#include <QTimer>

namespace tavern::app {

void UnavailableLogin::start()
{
    m_pending = LoginOutcome{LoginOutcome::End::Failed,
                             QStringLiteral("the login library (libtavern-login.so next to the program) could not be loaded; a "
                                            "token file already in the game folder is used"),
                             false};
    QTimer::singleShot(0, this, [this] {
        if (!m_pending)
            return;
        const LoginOutcome outcome = *m_pending;
        m_pending.reset();
        emit finished(outcome);
    });
}

void UnavailableLogin::cancel()
{
    if (m_pending)
        m_pending->end = LoginOutcome::End::Cancelled;
}

} // namespace tavern::app
