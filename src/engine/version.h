// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace tavern {

// The version every part of Tavern reports: the command line, the window and
// the logs read it from here so they can never disagree.
//
// Source: none outside the project. The number is Tavern's own release
// number, set by hand here (first when the skeleton was made, task 13);
// pkgbuild/PKGBUILD's pkgver must equal it, which `bin/install --lint`
// (a stage of bin/check) checks.
inline constexpr char version[] = "0.1.0";

} // namespace tavern
