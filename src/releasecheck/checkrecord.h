// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What Tavern remembers about its last look for a newer version, and when
// it may look again. The file is $XDG_STATE_HOME/tavern/release-check.json
// (the XDG Base Directory Specification's place for state that should
// survive a restart but is not worth keeping in a backup,
// https://specifications.freedesktop.org/basedir-spec/latest/), never the
// Tavern folder: the folder belongs to the game.
//
//   {
//     "format": 1,
//     "lastAttempt": "2026-11-30T12:00:00Z",
//     "failures": 0,
//     "latest": "0.2.0",
//     "dismissed": "0.2.0"
//   }
//
// "lastAttempt" is when a check last ended, well or not; "failures" how
// many checks in a row failed since the last good one; "latest" the version
// the last good answer named (missing: none offered); "dismissed" the
// newest version "Not now" was pressed for. A file that cannot be read
// counts as no file: the worst that does is one check too early.
//
// The rule (the project's own): at most one check a day. After a failure
// the next one comes a day later too, and each further failure in a row
// doubles the wait, up to a week, so a machine without the network, or an
// address that keeps refusing, is asked less and less often.

#include "result.h"
#include "tavernrelease.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QDateTime>
#include <QString>

#include <chrono>
#include <optional>

namespace tavern::releasecheck {

inline constexpr char recordFileName[] = "release-check.json";
// The file is a few dozen bytes; more is not Tavern's.
inline constexpr qint64 maxRecordBytes = 4096;

inline constexpr std::chrono::hours checkInterval{24};
inline constexpr std::chrono::hours longestWait{24 * 7};

struct CheckRecord {
    // UTC; invalid: never checked.
    QDateTime lastAttempt;
    int failures = 0;
    std::optional<ReleaseVersion> latest;
    std::optional<ReleaseVersion> dismissed;

    bool operator==(const CheckRecord &) const = default;
};

// $XDG_STATE_HOME/tavern/release-check.json (~/.local/state when unset).
QString defaultRecordPath();

Result<CheckRecord> parseCheckRecord(QByteArrayView bytes);
QByteArray serializeCheckRecord(const CheckRecord &record);

// The record at `path`; an empty one when there is none or it cannot be
// read (`why` then says why, for the log; empty when there is no file).
CheckRecord loadCheckRecord(const QString &path, QString *why = nullptr);
// Replaces the file atomically (its directory is made with mode 0700 when
// missing). Empty, or why it failed.
QString saveCheckRecord(const QString &path, const CheckRecord &record);

// When the next check may run. A record never checked, or one whose last
// attempt lies in the future (the clock was set back), is due at `now`.
QDateTime nextCheckDue(const CheckRecord &record, const QDateTime &now);

// The record after a check that ended at `now`: with the latest release's
// answer, or failed.
CheckRecord afterAnswer(CheckRecord record, const LatestRelease &answer, const QDateTime &now);
CheckRecord afterFailure(CheckRecord record, const QDateTime &now);

// The version the window offers: the latest one known, when it is newer
// than `running` and than the one dismissed.
std::optional<ReleaseVersion> versionToOffer(const CheckRecord &record, const ReleaseVersion &running);

} // namespace tavern::releasecheck
