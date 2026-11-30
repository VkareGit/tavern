// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The standard synthetic build: a made-up game, the same on every machine
// for a given seed, laid out like the recorded Hearthstone build so the
// tests that once read Blizzard's recorded responses reach the same paths
// of every parser. Its shape follows our own measurements of the recorded
// build (tools/verify_fixture_formats.py prints them), at about a hundredth
// of its size:
//
// - tags of eight types as in the real manifest (platform, region, locale,
//   texture format, category, content set, channel), files for macOS,
//   Windows, Android and iOS, five locales, two channels, and files that
//   only some regions carry;
// - every kind of path the install layout maps (src/engine/installlayout.h):
//   game data, the player icon, the rest of the app shell and the beta
//   launcher (both left out), and paths kept as they are, including look-
//   alikes the rules must not touch (a lower-case "hearthstone.app", a
//   ".app" further down, "data" in lower case);
// - two paths with the same content;
// - ESpecs with stored and zlib chunks mixed, chunk tables of one to a
//   dozen chunks, and the manifests encoded section by section;
// - three archives of new members, an archive of an earlier build that no
//   file uses any more, loose objects and their index;
// - an update (updatedGame) that changes, removes and adds files, as
//   Blizzard publishes a patch.
//
// Each file carries what the install should make of it, declared here as
// the file is made, so the install tests compare the plan with a list that
// does not come from the layout code they test.

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>

#include "syntheticbuild.h"

namespace tavern::test {

inline constexpr quint64 standardSeed = 1;
inline constexpr char standardRegion[] = "eu";
inline constexpr char standardLocale[] = "enUS";

struct SyntheticGame {
    QString versionsName;
    quint32 buildId = 0;
    QList<SyntheticFile> files;
    // For every file the standard selection (OSX, enUS, Production)
    // picks: its path in the game directory (empty when the install
    // leaves it out) and the name of the rule (installRuleName).
    QHash<QByteArray, QString> targets;
    QHash<QByteArray, QByteArray> rules;
};

// The tags, ESpecs and table rows of the standard build.
SyntheticLayout standardLayout();

SyntheticGame standardGame(quint64 seed = standardSeed);
// The update of `base`: some files changed, some removed, some added.
SyntheticGame updatedGame(const SyntheticGame &base, quint64 seed = standardSeed);

struct StandardBuilds {
    SyntheticGame game, updateGame;
    SyntheticBuild base, update;
};

// Both builds of `seed`, made once per process.
const StandardBuilds &standardBuilds(quint64 seed = standardSeed);

// Whether `file` carries every tag of `tags`.
bool hasTags(const SyntheticFile &file, const QList<QByteArray> &tags);

} // namespace tavern::test
