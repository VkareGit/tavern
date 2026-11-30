// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A request to stop, shared by everything one long operation runs: the
// content fetcher, the Unity player download, the installer's own loops.
// Written for task 26 (Ctrl+C cancels an install cleanly, draft 12) and
// draft 18 (ensurePlayer had no way to be cancelled).
//
// It is not a QObject: whoever starts a cancellable step subscribes a
// callback (typically one that cancels a Downloader's requests) and
// unsubscribes when the step ends; loops poll cancelled(). Everything runs
// in the one thread that owns the event loop, so a SIGINT handler must not
// call cancel() itself; it wakes the loop (a self-pipe and a
// QSocketNotifier) and the notifier's slot calls cancel().
//
// Written from no outside source: a list of callbacks of our own design
// (task 26, drafts 12 and 18; second review R17 for the network source's
// subscription). The way a signal reaches it follows Qt's documented pattern
// for Unix signals (https://doc.qt.io/qt-6/unix-signals.html: the handler only
// writes a byte, a QSocketNotifier reads it in the event loop; Qt shows it
// with a socket pair, Tavern uses a pipe), and
// signal-safety(7) (https://man7.org/linux/man-pages/man7/signal-safety.7.html)
// for why the handler does nothing else.

#include <QtGlobal>

#include <functional>
#include <map>

namespace tavern {

class CancelToken {
public:
    CancelToken() = default;
    CancelToken(const CancelToken &) = delete;
    CancelToken &operator=(const CancelToken &) = delete;

    // Marks the token and calls every subscriber once. Later calls do
    // nothing.
    void cancel();
    bool cancelled() const { return m_cancelled; }

    // `onCancel` runs at cancel(), or at once if the token is already
    // cancelled. The id is for unsubscribe().
    // Subscribing does not change the request to stop the token carries,
    // so a holder of a const token (one that may only watch) can do it.
    int subscribe(std::function<void()> onCancel) const;
    void unsubscribe(int id) const;

private:
    bool m_cancelled = false;
    mutable int m_nextId = 1;
    mutable std::map<int, std::function<void()>> m_subscribers;
};

// Subscribes for the lifetime of a scope; a null token is allowed and does
// nothing.
class CancelSubscription {
public:
    CancelSubscription(const CancelToken *token, std::function<void()> onCancel);
    ~CancelSubscription();
    CancelSubscription(const CancelSubscription &) = delete;
    CancelSubscription &operator=(const CancelSubscription &) = delete;

private:
    const CancelToken *m_token = nullptr;
    int m_id = 0;
};

inline bool isCancelled(const CancelToken *token)
{
    return token != nullptr && token->cancelled();
}

} // namespace tavern
