// SPDX-License-Identifier: GPL-3.0-or-later
#include "canceltoken.h"

#include <vector>

namespace tavern {

void CancelToken::cancel()
{
    if (m_cancelled)
        return;
    m_cancelled = true;
    // A callback may unsubscribe (or subscribe) while this runs, so the
    // list is copied first.
    std::vector<std::function<void()>> callbacks;
    for (const auto &[id, callback] : m_subscribers)
        callbacks.push_back(callback);
    for (const auto &callback : callbacks)
        callback();
}

int CancelToken::subscribe(std::function<void()> onCancel) const
{
    if (m_cancelled) {
        onCancel();
        return 0;
    }
    const int id = m_nextId++;
    m_subscribers.emplace(id, std::move(onCancel));
    return id;
}

void CancelToken::unsubscribe(int id) const
{
    m_subscribers.erase(id);
}

CancelSubscription::CancelSubscription(const CancelToken *token, std::function<void()> onCancel)
    : m_token(token)
{
    if (m_token)
        m_id = m_token->subscribe(std::move(onCancel));
}

CancelSubscription::~CancelSubscription()
{
    if (m_token && m_id != 0)
        m_token->unsubscribe(m_id);
}

} // namespace tavern
