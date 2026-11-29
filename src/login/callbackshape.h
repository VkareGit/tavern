#pragma once

// The shape of a login callback without its values, recorded once so card
// doc-7 can be confirmed from a real login (draft DRAFT-3: the card's
// callback shape, the ST field and the blizzard-hearthstone scheme rest on
// players' forum posts from 2022 because the earlier launcher's logs hide the
// query).
//
// What is kept: the scheme, the host and port, whether the path is empty,
// "/" or something else (only its length then), and the NAMES of the query
// fields in their order. Never a value: a field name is kept only if it
// looks like a name (letters, digits, "_", "-", "."; at most 64 characters),
// so even a malformed query whose "name" is really a value cannot be copied
// into the record.

#include <QByteArrayView>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace tavern::login {

struct CallbackShape {
    QString scheme;
    QString host;
    int port = -1;
    // "", "/" or "<other, N characters>".
    QString path;
    QStringList fieldNames;
    // Whether the address had a fragment (#...); its contents are not kept.
    bool hasFragment = false;
};

// From the encoded address (QUrl::toEncoded, or the bytes a browser hands to
// the scheme handler).
CallbackShape describeCallback(QByteArrayView encodedUrl);

// The record: the shape plus where the callback came from ("web-view" or
// "system-browser"), how the login ended ("token-saved" or a failure name)
// and when (UTC, ISO 8601).
QJsonObject callbackShapeRecord(const CallbackShape &shape, const QString &source, const QString &outcome);

// Writes the record to `path` (mode 0600, replaced atomically) unless a
// record of a login that ended with a saved token is already there: the
// first successful login is the one the card needs, and a failed callback
// before it is still worth keeping until then. Returns whether a record was
// written; a failure to write is not an error of the login and is only
// reported in `error`.
bool recordCallbackShape(const QString &path, const QJsonObject &record, QString *error = nullptr);

} // namespace tavern::login
