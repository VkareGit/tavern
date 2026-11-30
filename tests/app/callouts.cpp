// SPDX-License-Identifier: GPL-3.0-or-later
// The README's marked pictures (callouts.h). Each callout is a ring around
// one or more items of the window, found by object name in the visual tree,
// and, when it has a number, a disc with that number beside the ring. A
// disc's place is chosen from a short list around its ring: the first one
// that stays inside the picture, clear of every ring, every marked item and
// every other disc, and over no visible text of the window. A callout with
// no such place is an error, not a disc drawn on top of something.
// Source: our own window and its object names; nothing outside the project.

#include "callouts.h"

#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QQuickItem>
#include <QQuickWindow>

#include <algorithm>
#include <cmath>

namespace tavern::test {

namespace {

// Sizes in the window's own (logical) pixels.
constexpr qreal ringGap = 3;     // from the marked item to the ring's middle
constexpr qreal ringWidth = 2.5; // the accent line
constexpr qreal edgeWidth = 5;   // the dark line under it, so it reads on light and dark
constexpr qreal discRadius = 11;
constexpr qreal discGap = 4; // between a ring's outside and a disc
constexpr qreal cropMargin = 20;
const QColor dark(12, 12, 14);

struct Callout {
    int number = 0; // 0: a ring alone
    QStringList items;
    QString side;
    QRectF target;   // the marked items, on screen
    QRectF ring;     // the ring's middle line
    qreal radius = 0;
    QPainterPath outside; // everything the ring covers, its target included
    QPainterPath line;    // the same to the accent line's outer edge: two rings may share their dark edge
    QPointF disc;
};

QJsonArray pictures(const QString &path)
{
    static QHash<QString, QJsonArray> read;
    if (!read.contains(path)) {
        QFile file(path);
        const QByteArray bytes = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        read.insert(path, QJsonDocument::fromJson(bytes).object().value("pictures").toArray());
    }
    return read.value(path);
}

bool drawn(QQuickItem *item)
{
    for (; item; item = item->parentItem())
        if (!item->isVisible() || item->opacity() == 0)
            return false;
    return true;
}

// The part of an item that is on screen: clipped by every clipping ancestor
// (the settings page scrolls) and by the window.
QRectF onScreen(QQuickWindow *window, QQuickItem *item, const QRectF &rect)
{
    QRectF box = item->mapRectToScene(rect);
    for (QQuickItem *ancestor = item->parentItem(); ancestor; ancestor = ancestor->parentItem())
        if (ancestor->clip())
            box &= ancestor->mapRectToScene(QRectF(0, 0, ancestor->width(), ancestor->height()));
    return box & QRectF(0, 0, window->width(), window->height());
}

QList<QQuickItem *> drawnItems(QQuickWindow *window)
{
    QList<QQuickItem *> items;
    QList<QQuickItem *> pending{window->contentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        if (!item->isVisible() || item->opacity() == 0)
            continue;
        items.append(item);
        pending.append(item->childItems());
    }
    return items;
}

QQuickItem *shownItem(QQuickWindow *window, const QString &name)
{
    for (QQuickItem *item : drawnItems(window))
        if (item->objectName() == name && drawn(item) &&
            !onScreen(window, item, QRectF(0, 0, item->width(), item->height())).isEmpty())
            return item;
    return nullptr;
}

// Where the glyphs of every visible text are: a text item is often wider
// than what it writes (it fills its column), so the box is its content's
// size, placed by its alignment.
QList<QRectF> textBoxes(QQuickWindow *window)
{
    QList<QRectF> boxes;
    for (QQuickItem *item : drawnItems(window)) {
        if (!(item->inherits("QQuickText") || item->inherits("QQuickTextEdit") || item->inherits("QQuickTextInput")))
            continue;
        if (item->property("text").toString().trimmed().isEmpty())
            continue;
        const qreal width = std::min(item->width(), item->property("contentWidth").toReal());
        const qreal height = std::min(item->height(), item->property("contentHeight").toReal());
        const int horizontal = item->property("effectiveHorizontalAlignment").toInt();
        const int vertical = item->property("verticalAlignment").toInt();
        const qreal x = horizontal & Qt::AlignRight     ? item->width() - width
                        : horizontal & Qt::AlignHCenter ? (item->width() - width) / 2
                                                        : 0;
        const qreal y = vertical & Qt::AlignBottom    ? item->height() - height
                        : vertical & Qt::AlignVCenter ? (item->height() - height) / 2
                                                      : 0;
        const QRectF box = onScreen(window, item, QRectF(x, y, width, height));
        if (!box.isEmpty())
            boxes.append(box);
    }
    return boxes;
}

QPainterPath roundedRect(const QRectF &rect, qreal radius)
{
    QPainterPath path;
    path.addRoundedRect(rect, radius, radius);
    return path;
}

QPainterPath discPath(const QPointF &centre, qreal grow = 0)
{
    QPainterPath path;
    path.addEllipse(centre, discRadius + grow, discRadius + grow);
    return path;
}

// The places a disc may take around a ring, in the order tried; `side`
// puts one name first.
QList<QPointF> discPlaces(const Callout &callout)
{
    const qreal half = edgeWidth / 2;
    const QRectF out = callout.ring.adjusted(-half, -half, half, half);
    const qreal reach = discGap + discRadius;
    const qreal corner = callout.radius + half;
    const qreal diagonal = (corner + reach) / std::sqrt(2.0);
    const QPointF topRight(out.right() - corner, out.top() + corner);
    const QPointF topLeft(out.left() + corner, out.top() + corner);
    const QPointF bottomRight(out.right() - corner, out.bottom() - corner);
    const QPointF bottomLeft(out.left() + corner, out.bottom() - corner);
    QList<QPair<QString, QPointF>> places{
        {"right", {out.right() + reach, out.center().y()}},
        {"left", {out.left() - reach, out.center().y()}},
        {"above-right", topRight + QPointF(diagonal, -diagonal)},
        {"above-left", topLeft + QPointF(-diagonal, -diagonal)},
        {"below-right", bottomRight + QPointF(diagonal, diagonal)},
        {"below-left", bottomLeft + QPointF(-diagonal, diagonal)},
        {"above", {out.center().x(), out.top() - reach}},
        {"below", {out.center().x(), out.bottom() + reach}},
        {"above-end", {out.right() - corner, out.top() - reach}},
        {"above-start", {out.left() + corner, out.top() - reach}},
        {"below-end", {out.right() - corner, out.bottom() + reach}},
        {"below-start", {out.left() + corner, out.bottom() + reach}},
    };
    std::stable_partition(places.begin(), places.end(), [&](const auto &place) { return place.first == callout.side; });
    QList<QPointF> points;
    for (const auto &place : places)
        points.append(place.second);
    return points;
}

QString name(const Callout &callout)
{
    return callout.number ? QString("callout %1 (%2)").arg(callout.number).arg(callout.items.join(", "))
                          : QString("ring (%1)").arg(callout.items.join(", "));
}

QString drawPicture(QQuickWindow *window, const QImage &frame, const QJsonObject &picture, const QColor &accent,
                    const QString &directory)
{
    const QString file = picture.value("file").toString();
    const QString where = "callouts " + file + ": ";
    const QRectF whole(0, 0, window->width(), window->height());

    // The rings, from where the items are now.
    QList<Callout> callouts;
    for (const QJsonValue value : picture.value("callouts").toArray()) {
        const QJsonObject entry = value.toObject();
        Callout callout;
        callout.number = entry.value("number").toInt();
        callout.side = entry.value("side").toString();
        for (const QJsonValue item : entry.value("items").toArray())
            callout.items.append(item.toString());
        if (callout.items.isEmpty())
            return where + "a callout names no item";
        for (const QString &itemName : callout.items) {
            QQuickItem *item = shownItem(window, itemName);
            if (!item)
                return where + itemName + " is not on screen in state " + picture.value("state").toString();
            callout.target |= onScreen(window, item, QRectF(0, 0, item->width(), item->height()));
        }
        callout.ring = callout.target.adjusted(-ringGap, -ringGap, ringGap, ringGap);
        // A button's ring is a pill, as the buttons are; a card's is rounded
        // as the cards are.
        callout.radius = callout.ring.height() <= 64 ? std::min(callout.ring.height(), callout.ring.width()) / 2 : 18.0;
        const qreal half = edgeWidth / 2;
        callout.outside = roundedRect(callout.ring.adjusted(-half, -half, half, half), callout.radius + half);
        const qreal accentHalf = ringWidth / 2;
        callout.line = roundedRect(callout.ring.adjusted(-accentHalf, -accentHalf, accentHalf, accentHalf),
                                   callout.radius + accentHalf);
        callouts.append(callout);
    }

    // The picture's frame: the whole window, or columns of it.
    const QJsonObject crop = picture.value("crop").toObject();
    QRectF area = whole;
    if (!crop.isEmpty()) {
        area.setLeft(crop.value("left").toDouble(0));
        area.setRight(crop.value("right").toDouble(whole.right()));
    }
    const QRectF inside = area.adjusted(2, 2, -2, -2);

    for (qsizetype i = 0; i < callouts.size(); ++i) {
        if (!inside.contains(callouts[i].outside.boundingRect()))
            return where + name(callouts[i]) + " reaches out of the picture";
        for (qsizetype j = i + 1; j < callouts.size(); ++j)
            if (callouts[i].line.intersects(callouts[j].line))
                return where + name(callouts[i]) + " runs into " + name(callouts[j]);
    }

    // The numbers, one after another: each takes the first free place.
    const QList<QRectF> texts = textBoxes(window);
    QList<QPointF> placed;
    for (Callout &callout : callouts) {
        if (!callout.number)
            continue;
        bool found = false;
        for (const QPointF &centre : discPlaces(callout)) {
            const QPainterPath disc = discPath(centre, 1);
            if (!inside.contains(disc.boundingRect()))
                continue;
            if (std::any_of(callouts.begin(), callouts.end(), [&](const Callout &other) { return other.outside.intersects(disc); }))
                continue;
            if (std::any_of(placed.begin(), placed.end(), [&](const QPointF &other) { return discPath(other, 2).intersects(disc); }))
                continue;
            if (std::any_of(texts.begin(), texts.end(), [&](const QRectF &text) { return disc.intersects(text); }))
                continue;
            callout.disc = centre;
            placed.append(centre);
            found = true;
            break;
        }
        if (!found)
            return where + name(callout) + " finds no place for its number clear of rings, numbers and text";
    }

    // The frame's rows: fixed, or around everything marked (and the items
    // named in "around") with a margin.
    if (crop.contains("top") || crop.contains("bottom") || crop.contains("around")) {
        QRectF marked;
        for (const Callout &callout : callouts) {
            marked |= callout.outside.boundingRect();
            if (callout.number)
                marked |= discPath(callout.disc).boundingRect();
        }
        for (const QJsonValue around : crop.value("around").toArray()) {
            QQuickItem *item = shownItem(window, around.toString());
            if (!item)
                return where + around.toString() + " is not on screen";
            marked |= onScreen(window, item, QRectF(0, 0, item->width(), item->height()));
        }
        const qreal margin = crop.value("margin").toDouble(cropMargin);
        area.setTop(crop.contains("top") ? crop.value("top").toDouble() : std::max(0.0, marked.top() - margin));
        area.setBottom(crop.contains("bottom") ? crop.value("bottom").toDouble()
                                               : std::min(whole.bottom(), marked.bottom() + margin));
        for (const Callout &callout : callouts)
            if (!area.contains(callout.outside.boundingRect()))
                return where + name(callout) + " reaches out of the fixed rows";
    }

    // From the sizes: the software renderer's grab does not always carry its
    // device pixel ratio.
    const qreal ratio = qreal(frame.width()) / window->width();
    QImage image = frame.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::TextAntialiasing);
        painter.scale(ratio, ratio);
        for (const Callout &callout : callouts) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(dark, edgeWidth));
            painter.drawRoundedRect(callout.ring, callout.radius, callout.radius);
            painter.setPen(QPen(accent, ringWidth));
            painter.drawRoundedRect(callout.ring, callout.radius, callout.radius);
        }
        QFont font = QGuiApplication::font();
        font.setPixelSize(13);
        font.setBold(true);
        painter.setFont(font);
        for (const Callout &callout : callouts) {
            if (!callout.number)
                continue;
            painter.setPen(QPen(dark, 2));
            painter.setBrush(accent);
            painter.drawEllipse(callout.disc, discRadius, discRadius);
            painter.setPen(dark);
            const QRectF box(callout.disc - QPointF(discRadius, discRadius), QSizeF(2 * discRadius, 2 * discRadius));
            painter.drawText(box, Qt::AlignCenter, QString::number(callout.number));
        }
    }
    const QRect pixels =
        QRectF(area.x() * ratio, area.y() * ratio, area.width() * ratio, area.height() * ratio).toAlignedRect() &
        image.rect();
    QImage out = image.copy(pixels).convertToFormat(QImage::Format_RGB32);

    // What the picture shows, kept in the file: bin/readme-screenshots
    // --check compares it with the definition without decoding a pixel.
    out.setText("Tavern-Callouts", QString::fromUtf8(QJsonDocument(picture).toJson(QJsonDocument::Compact)));
    QDir().mkpath(directory + "/callouts");
    // Quality 0 is zlib's strongest compression: smaller files, the same pixels.
    if (!out.save(directory + "/callouts/" + file + ".png", "PNG", 0))
        return where + "cannot write " + directory + "/callouts/" + file + ".png";
    QStringList report;
    for (const Callout &callout : callouts)
        report.append(callout.number ? QString("%1 at %2,%3").arg(callout.number).arg(callout.disc.x()).arg(callout.disc.y())
                                     : QString("ring %1").arg(callout.items.join("+")));
    qInfo().noquote() << QString("callouts %1: %2x%3 from %4,%5; %6")
                             .arg(file).arg(out.width()).arg(out.height())
                             .arg(area.x()).arg(area.y()).arg(report.join("; "));
    return {};
}

} // namespace

QString drawCallouts(QQuickWindow *window, const QImage &frame, const QString &shot, const QColor &accent,
                     const QString &directory)
{
    const QString path = qEnvironmentVariable("TAVERN_APP_CALLOUTS");
    if (path.isEmpty())
        return {};
    const QJsonArray all = pictures(path);
    if (all.isEmpty())
        return "callouts: no pictures in " + path;
    // A picture marked "online" (Battle.net's own login page) is drawn only
    // by the run that loads the real page; the others only by the run that
    // does not.
    const bool online = qEnvironmentVariable("TAVERN_APP_REAL_LOGIN") == QLatin1String("1");
    for (const QJsonValue value : all) {
        const QJsonObject picture = value.toObject();
        if ("en-default-" + picture.value("state").toString() != shot || picture.value("online").toBool() != online)
            continue;
        const QString problem = drawPicture(window, frame, picture, accent, directory);
        if (!problem.isEmpty())
            return problem;
    }
    return {};
}

} // namespace tavern::test
