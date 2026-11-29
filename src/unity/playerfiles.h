// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The six files of the Linux Unity player that go into the game directory,
// and where. Written from behaviour card doc-5 ("Karta: odtwarzacz Unity"),
// fact F4: the payload's non-development Mono variant
// (Variations/linux64_player_nondevelopment_mono) gives exactly these files,
// byte for byte equal to reference/unity-player/6000.3.11f1 and to the
// working install in reference/game. Nothing else of the package is copied:
// Data/Managed and "unity default resources" would overwrite the game's own
// files (F4, "Nie kopiować"), the debug symbols and libdecor are not needed.
//
// The executable is renamed: the player looks for "<name>_Data" next to
// itself, so Bin/Hearthstone.x86_64 reads Bin/Hearthstone_Data (F4).

#include <QString>

#include <array>

namespace tavern::unity {

struct PlayerFile {
    // Inside the payload, as CpioEntry::name gives it (no leading "./").
    const char *source;
    // Relative to the game directory.
    const char *target;
};

inline constexpr char playerVariant[] = "Variations/linux64_player_nondevelopment_mono";

inline constexpr std::array<PlayerFile, 6> playerFiles{{
    {"Variations/linux64_player_nondevelopment_mono/LinuxPlayer", "Bin/Hearthstone.x86_64"},
    {"Variations/linux64_player_nondevelopment_mono/UnityPlayer.so", "Bin/UnityPlayer.so"},
    {"Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/etc/mono/config",
     "Bin/Hearthstone_Data/MonoBleedingEdge/etc/mono/config"},
    {"Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/x86_64/libmonobdwgc-2.0.so",
     "Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libmonobdwgc-2.0.so"},
    {"Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/x86_64/libmono-native.so",
     "Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libmono-native.so"},
    {"Variations/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge/x86_64/libMonoPosixHelper.so",
     "Bin/Hearthstone_Data/MonoBleedingEdge/x86_64/libMonoPosixHelper.so"},
}};

// The index into playerFiles of the file stored under `source`, or -1.
int playerFileIndex(const QString &source);

} // namespace tavern::unity
