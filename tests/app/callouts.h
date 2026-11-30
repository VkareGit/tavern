// SPDX-License-Identifier: GPL-3.0-or-later
// The README's marked pictures: rings around named items of the window and
// numbered discs beside them, drawn from the items' places on screen, so the
// pictures are made again with the window's screenshots. What to mark is
// docs/screenshots/callouts.json; bin/readme-screenshots names it in
// TAVERN_APP_CALLOUTS and turns its legend texts into the README's lists.
// Source: our own window; nothing outside the project.

#pragma once

#include <QColor>
#include <QImage>
#include <QString>

class QQuickWindow;

namespace tavern::test {

// For every picture of the definition whose shot is `shot` (the
// screenshot's name, "en-default-ready"), draws its callouts on `frame`
// (the window as just grabbed), crops it as the definition says and saves
// it as `directory`/callouts/<file>.png, with the definition's entry kept
// in the file's "Tavern-Callouts" text chunk. Does nothing without
// TAVERN_APP_CALLOUTS. A picture marked "online" is drawn only when
// TAVERN_APP_REAL_LOGIN=1 (the run with Battle.net's real login page), the
// others only without it. Returns what went wrong, or an empty string: an item
// that is not on screen, or a number that finds no place clear of the
// rings, the other numbers, the marked items and the window's texts.
QString drawCallouts(QQuickWindow *window, const QImage &frame, const QString &shot, const QColor &accent,
                     const QString &directory);

} // namespace tavern::test
