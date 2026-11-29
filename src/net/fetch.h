// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Blocking front end of the Downloader for the command line: hands the
// requests to a Downloader and spins a local QEventLoop until each one has
// finished, then returns the outcomes in the order of the requests.
//
// It cannot hang: it only waits for finished() signals, and the Downloader
// emits exactly one per request within a bounded time (see downloader.h).
// It needs a QCoreApplication (the event loop machinery) and must be called
// from the Downloader's thread; otherwise it waits for nothing and returns
// InvalidRequest for every request. The loop processes all events, so a
// QSocketNotifier for SIGINT or a timer may call downloader.cancelAll()
// while it waits, and the call then returns at once with Cancelled
// outcomes. If the Downloader is deleted while waiting, the unfinished
// requests come back as Cancelled.
//
// Written from no outside source: a thin blocking wrapper of our own (task
// 22) over the Downloader's guarantee in downloader.h, using Qt's
// QEventLoop as documented; tests/net checks it against a local server.

#include "downloader.h"

#include <vector>

namespace tavern::net {

std::vector<Outcome> fetchAll(Downloader &downloader, std::vector<Request> requests);
Outcome fetch(Downloader &downloader, Request request);

} // namespace tavern::net
