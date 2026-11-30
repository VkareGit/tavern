// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Written by qmake from packaging/project.env (common.pri).
#include "tavern_project.h"

namespace tavern {

// The version every part of Tavern reports: the command line, the window and
// the logs read it from here so they can never disagree.
//
// Source: none outside the project. The number is Tavern's own release
// number, set by hand in packaging/project.env; the Arch recipes, the
// AppImage's name and bin/release read the same file.
inline constexpr char version[] = TAVERN_VERSION;

// Where the project is published (packaging/project.env). Release vX.Y.Z has
// its page at <repositoryUrl>/releases/tag/vX.Y.Z.
inline constexpr char repositoryUrl[] = TAVERN_REPOSITORY_URL;

} // namespace tavern
