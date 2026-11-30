// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Bin/Hearthstone_Data/Resources/UnityPlayer.png, the window icon the Linux
// Unity player looks for, cut out of Blizzard's PlayerIcon.icns. Written
// from our comparison with the reference install: the reference install's PNG is the content of the icns element
// "ic08" without its 8-byte element header, bytes [42 299, 185 703) of the
// recorded icon, MD5 994afa025f23dae8dd9347ab3d609645.
//
// The icns layout (public: https://en.wikipedia.org/wiki/Apple_Icon_Image_format):
// "icns", a 4-byte big-endian length of the whole file, then elements, each
// a 4-byte type, a 4-byte big-endian length that counts its own 8 header
// bytes, and the data.

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

#include "result.h"

namespace tavern::install {

inline constexpr char playerIconSource[] = "Bin/Hearthstone_Data/Resources/PlayerIcon.icns";
inline constexpr char playerIconTarget[] = "Bin/Hearthstone_Data/Resources/UnityPlayer.png";

// The data of the element `type` (4 ASCII bytes) of an icns file.
Result<QByteArray> icnsElement(QByteArrayView icns, QByteArrayView type);

// Writes the PNG next to the icon (mode 0644) unless it already holds those
// bytes. NotFound when the game has no PlayerIcon.icns.
Status writePlayerIcon(const QString &gameDir);
// The same in the tree open at `tree`, read and written beneath that handle
// (src/engine/dirhandle.h); `where` names the tree in messages.
Status writePlayerIconAt(int tree, const QString &where);

} // namespace tavern::install
