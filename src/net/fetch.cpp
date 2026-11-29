// SPDX-License-Identifier: GPL-3.0-or-later
#include "fetch.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QPointer>
#include <QThread>

#include <map>

namespace tavern::net {

std::vector<Outcome> fetchAll(Downloader &downloader, std::vector<Request> requests)
{
    std::vector<Outcome> outcomes(requests.size());
    if (requests.empty())
        return outcomes;
    if (!QCoreApplication::instance() || downloader.thread() != QThread::currentThread()) {
        for (Outcome &outcome : outcomes) {
            outcome.error = NetError::InvalidRequest;
            outcome.message = QStringLiteral("fetchAll needs a QCoreApplication and the Downloader's own thread");
        }
        return outcomes;
    }

    QEventLoop loop;
    std::map<RequestId, std::size_t> waiting;
    QPointer<Downloader> alive(&downloader);
    // Connected before anything is queued; the Downloader never emits from
    // inside enqueue(), but this keeps the helper correct even if it did.
    const auto onFinished = QObject::connect(&downloader, &Downloader::finished, &loop,
                                             [&](RequestId id, const Outcome &outcome) {
                                                 const auto it = waiting.find(id);
                                                 if (it == waiting.end())
                                                     return;
                                                 outcomes[it->second] = outcome;
                                                 waiting.erase(it);
                                                 if (waiting.empty())
                                                     loop.quit();
                                             });
    const auto onDestroyed = QObject::connect(&downloader, &QObject::destroyed, &loop, [&] { loop.quit(); });

    for (std::size_t i = 0; i < requests.size(); ++i)
        waiting.emplace(downloader.enqueue(std::move(requests[i])), i);
    if (!waiting.empty())
        loop.exec();

    if (alive) {
        QObject::disconnect(onFinished);
        QObject::disconnect(onDestroyed);
    }
    for (const auto &[id, index] : waiting) {
        outcomes[index].error = NetError::Cancelled;
        outcomes[index].message = QStringLiteral("the downloader was deleted while the request ran");
    }
    return outcomes;
}

Outcome fetch(Downloader &downloader, Request request)
{
    std::vector<Request> one;
    one.push_back(std::move(request));
    return std::move(fetchAll(downloader, std::move(one)).front());
}

} // namespace tavern::net
