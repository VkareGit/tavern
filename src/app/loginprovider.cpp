#include "loginprovider.h"

#include <QTimer>

namespace tavern::app {

void UnavailableLogin::start()
{
    m_pending = LoginOutcome{LoginOutcome::End::Failed,
                             QStringLiteral("logging in from Tavern is not built yet (task 35); a token file already in the game "
                                            "folder is used")};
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
