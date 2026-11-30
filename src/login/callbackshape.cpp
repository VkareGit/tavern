// SPDX-License-Identifier: GPL-3.0-or-later
#include "callbackshape.h"

#include "atomicfile.h"
#include "loginpolicy.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <span>

namespace tavern::login {

namespace {

constexpr qsizetype maxFields = 32;
constexpr qint64 maxRecordSize = 64 * 1024;

bool nameCharacter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'
        || c == '.';
}

bool looksLikeName(QByteArrayView text, qsizetype limit)
{
    if (text.isEmpty() || text.size() > limit)
        return false;
    for (char c : text)
        if (!nameCharacter(c))
            return false;
    return true;
}

// The fields a real login was seen to return; recorded by name, every other one as
// "<other>".
bool knownField(QByteArrayView name)
{
    for (const char *known : {"ST", "STT", "accountId", "flowTrackingId", "flow_type"})
        if (name == QByteArrayView(known))
            return true;
    return false;
}

const QString other = QStringLiteral("<other>");

} // namespace

CallbackShape describeCallback(QByteArrayView url)
{
    CallbackShape shape;
    const qsizetype schemeEnd = url.indexOf(QByteArrayView("://"));
    if (schemeEnd <= 0) {
        shape.scheme = other;
        return shape;
    }
    const QByteArrayView scheme = url.first(schemeEnd);
    const QString schemeText = looksLikeName(scheme, 32) ? QString::fromLatin1(scheme).toLower() : QString();
    shape.scheme = isCallbackScheme(QStringView(schemeText)) ? schemeText : other;

    QByteArrayView rest = url.sliced(schemeEnd + 3);
    const qsizetype fragment = rest.indexOf('#');
    if (fragment >= 0) {
        shape.hasFragment = true;
        rest = rest.first(fragment);
    }
    QByteArrayView query;
    const qsizetype question = rest.indexOf('?');
    if (question >= 0) {
        query = rest.sliced(question + 1);
        rest = rest.first(question);
    }
    const qsizetype slash = rest.indexOf('/');
    const QByteArrayView authority = slash >= 0 ? rest.first(slash) : rest;
    const QByteArrayView path = slash >= 0 ? rest.sliced(slash) : QByteArrayView();

    QByteArrayView host = authority;
    const qsizetype colon = authority.lastIndexOf(':');
    if (colon >= 0) {
        host = authority.first(colon);
        bool ok = false;
        const int port = QByteArray(authority.sliced(colon + 1)).toInt(&ok);
        shape.port = ok && port >= 0 && port <= 65535 ? port : -2;
    }
    shape.host = host.isEmpty() ? QString()
               : QByteArray(host).toLower() == "localhost" ? QStringLiteral("localhost")
                                                           : other;

    if (path.isEmpty())
        shape.path = QString();
    else if (path == QByteArrayView("/"))
        shape.path = QStringLiteral("/");
    else
        shape.path = other;

    if (!query.isEmpty()) {
        qsizetype start = 0;
        while (start <= query.size() && shape.fieldNames.size() < maxFields) {
            qsizetype end = query.indexOf('&', start);
            if (end < 0)
                end = query.size();
            const QByteArrayView field = query.sliced(start, end - start);
            if (!field.isEmpty()) {
                const qsizetype equals = field.indexOf('=');
                const QByteArrayView name = equals >= 0 ? field.first(equals) : field;
                shape.fieldNames.append(knownField(name) ? QString::fromLatin1(name) : other);
            }
            start = end + 1;
        }
    }
    return shape;
}

QJsonObject callbackShapeRecord(const CallbackShape &shape, const QString &source, const QString &outcome)
{
    QJsonObject record;
    record.insert(QStringLiteral("recorded"),
                  QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    record.insert(QStringLiteral("source"), source);
    record.insert(QStringLiteral("outcome"), outcome);
    record.insert(QStringLiteral("scheme"), shape.scheme);
    record.insert(QStringLiteral("host"), shape.host);
    record.insert(QStringLiteral("port"), shape.port);
    record.insert(QStringLiteral("path"), shape.path);
    record.insert(QStringLiteral("fields"), QJsonArray::fromStringList(shape.fieldNames));
    record.insert(QStringLiteral("fragment"), shape.hasFragment);
    record.insert(QStringLiteral("note"),
                  QStringLiteral("Field names only, never values: the shape of the login's callback."));
    return record;
}

bool recordCallbackShape(const QString &path, const QJsonObject &record, QString *error)
{
    if (path.isEmpty())
        return false;
    const auto existing = game::readSmallFile(path, maxRecordSize);
    if (existing.ok()) {
        const QJsonObject old = QJsonDocument::fromJson(existing.value()).object();
        if (old.value(QStringLiteral("outcome")).toString() == QLatin1String("token-saved"))
            return false;
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error)
            *error = QStringLiteral("cannot create the directory of %1").arg(path);
        return false;
    }
    const QByteArray bytes = QJsonDocument(record).toJson(QJsonDocument::Indented);
    const auto written = game::writeFileAtomically(
        path, std::span(reinterpret_cast<const unsigned char *>(bytes.constData()), static_cast<std::size_t>(bytes.size())),
        0600);
    if (!written.ok()) {
        if (error)
            *error = written.failure().message;
        return false;
    }
    return true;
}

} // namespace tavern::login
