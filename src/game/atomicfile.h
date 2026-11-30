// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Replacing a file so that a reader (the game, a crash, a second Tavern)
// sees either the old contents or the new ones, never a half-written file.
// Used for the login token (mode 0600, written atomically), client.config
// and the game's options file, which the game reads from its working
// directory and its own home (our trials with a copy of the game).
//
// The steps: a temporary file is created in the target's own directory
// (mkostemp, so it is new, exclusive and 0600 from its first moment), set
// to the final mode with fchmod (umask has no say), written in full,
// fsync'ed and renamed over the target; then the directory is fsync'ed so
// the rename itself survives a power cut. rename() replaces a symlink at
// the target instead of writing through it, so a planted link cannot
// redirect the token into another file. QSaveFile is not used because it
// follows a symlink at the target.

#include "gameresult.h"

#include <QByteArray>
#include <QString>

#include <span>

#include <sys/types.h>

namespace tavern::game {

// Writes `bytes` to `path` as described above. The directory must exist
// (NotFound otherwise). On any failure up to the rename the target is
// untouched and the temporary file is removed; only a failed fsync of the
// directory is reported after the target was already replaced.
GameStatus writeFileAtomically(const QString &path, std::span<const unsigned char> bytes, mode_t mode);

// Reads a whole file of at most `limit` bytes: NotFound when it does not
// exist, TooLarge past the limit. Follows a symlink (reading through one is
// harmless; writing replaces it).
GameResult<QByteArray> readSmallFile(const QString &path, qint64 limit);

} // namespace tavern::game
