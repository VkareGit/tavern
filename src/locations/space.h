// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// How much room a Tavern folder needs, before the patch service has
// named a build. Written from our own measurement of the recorded build
// (build/recordings/37.0.2.256589.255790-eu, not part of the repository)
// and the reference player, as
// below. The numbers are measured, not guessed; tests/locations
// checks them against the recorded build each time the tests run:
//
//   game files   13 197 253 491 B: the plan of the recorded build
//                37.0.2.256589.255790 (eu, enUS), `tavern plan --region eu
//                --locale enUS --fixtures build/recordings/37.0.2.256589.255790-eu
//                --json`, totals.bytes
//   Unity player     47 148 940 B: the player files Tavern puts into the
//                game (reference/unity-player/6000.3.11f1, `du -sb`)
//
// and only while it downloads, in the same folder:
//
//   the store's share   721 309 788 B: the downloads in flight before each
//                is moved into the game (installer.h, step 1), at most the 8
//                that `tavern install` runs at once, so at most the 8 largest
//                planned files of that build
//   the Unity package    81 319 771 B: in the side directory's cache until it
//                is unpacked (src/unity/releaseapi.h)
//
// Together about 14 GB. A newer build may be somewhat larger; the installer
// itself still stops with "not enough space" if the disk fills up.

#include <QtGlobal>

namespace tavern::locations {

inline constexpr qint64 gameFilesBytes = 13'197'253'491;
inline constexpr qint64 playerBytes = 47'148'940;
inline constexpr qint64 storeShareBytes = 721'309'788;
inline constexpr qint64 playerPackageBytes = 81'319'771;

// What stays: the game as installed.
inline constexpr qint64 gameBytes = gameFilesBytes + playerBytes;
// What is needed on top of it while the first install downloads.
inline constexpr qint64 downloadBytes = storeShareBytes + playerPackageBytes;

} // namespace tavern::locations
