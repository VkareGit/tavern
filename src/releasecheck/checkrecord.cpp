// SPDX-License-Identifier: GPL-3.0-or-later
// The release check's record and its schedule (checkrecord.h, which names
// the sources).
#include "checkrecord.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <cmath>

namespace tavern::releasecheck {

namespace {

Error malformed(const QString &message)
{
    return makeError(ErrorKind::Malformed, QStringLiteral("release check record: ") + message);
}

Result<std::optional<ReleaseVersion>> versionField(const QJsonObject &object, const char *name)
{
    const QJsonValue value = object.value(QLatin1String(name));
    if (value.isUndefined() || value.isNull())
        return std::optional<ReleaseVersion>();
    const auto version = parseVersion(value.toString());
    if (!value.isString() || !version)
        return malformed(QStringLiteral("%1 is not a version").arg(QLatin1String(name)));
    return std::optional<ReleaseVersion>(version);
}

// A time; invalid when the field is missing. Only the form
// serializeCheckRecord writes: ISO 8601 in UTC to the second, "Z" at the end.
Result<QDateTime> timeField(const QJsonObject &object, const char *name)
{
    const QJsonValue value = object.value(QLatin1String(name));
    if (value.isUndefined())
        return QDateTime();
    const QString text = value.toString();
    const QDateTime time = QDateTime::fromString(text, Qt::ISODate).toUTC();
    if (!value.isString() || !time.isValid() || time.toString(Qt::ISODate) != text)
        return malformed(QStringLiteral("%1 is not a UTC time").arg(QLatin1String(name)));
    return time;
}

} // namespace

QString defaultRecordPath()
{
    QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (!QDir::isAbsolutePath(state))
        state = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir::cleanPath(state) + QStringLiteral("/tavern/") + QLatin1String(recordFileName);
}

Result<CheckRecord> parseCheckRecord(QByteArrayView bytes)
{
    if (bytes.size() > maxRecordBytes)
        return makeError(ErrorKind::TooLarge, QStringLiteral("release check record: %1 bytes").arg(bytes.size()));
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes.toByteArray(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return malformed(QStringLiteral("not a JSON object"));
    const QJsonObject object = document.object();
    if (object.value(QLatin1String("format")).toInt(0) != 1 || !object.value(QLatin1String("format")).isDouble())
        return malformed(QStringLiteral("not format 1"));

    CheckRecord record;
    auto attempt = timeField(object, "lastAttempt");
    if (!attempt)
        return attempt.error();
    record.lastAttempt = *attempt;
    const QJsonValue failures = object.value(QLatin1String("failures"));
    if (!failures.isUndefined()) {
        const double count = failures.toDouble(-1);
        if (!failures.isDouble() || count < 0 || count > 1000 || count != std::floor(count))
            return malformed(QStringLiteral("failures is not a count"));
        record.failures = int(count);
    }
    auto latest = versionField(object, "latest");
    if (!latest)
        return latest.error();
    record.latest = *latest;
    auto dismissed = versionField(object, "dismissed");
    if (!dismissed)
        return dismissed.error();
    record.dismissed = *dismissed;
    auto handFailure = timeField(object, "lastHandFailure");
    if (!handFailure)
        return handFailure.error();
    record.lastHandFailure = *handFailure;
    return record;
}

QByteArray serializeCheckRecord(const CheckRecord &record)
{
    QJsonObject object{{QStringLiteral("format"), 1}};
    if (record.lastAttempt.isValid())
        object.insert(QStringLiteral("lastAttempt"), record.lastAttempt.toUTC().toString(Qt::ISODate));
    object.insert(QStringLiteral("failures"), record.failures);
    if (record.latest)
        object.insert(QStringLiteral("latest"), record.latest->text());
    if (record.dismissed)
        object.insert(QStringLiteral("dismissed"), record.dismissed->text());
    if (record.lastHandFailure.isValid())
        object.insert(QStringLiteral("lastHandFailure"), record.lastHandFailure.toUTC().toString(Qt::ISODate));
    return QJsonDocument(object).toJson(QJsonDocument::Indented);
}

CheckRecord loadCheckRecord(const QString &path, QString *why)
{
    if (why)
        why->clear();
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink())
        return {};
    // Not a pipe or a device, which a read could wait on.
    if (!info.isFile()) {
        if (why)
            *why = QStringLiteral("%1 is not a regular file").arg(path);
        return {};
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (why)
            *why = QStringLiteral("cannot read %1: %2").arg(path, file.errorString());
        return {};
    }
    const QByteArray bytes = file.read(maxRecordBytes + 1);
    auto record = parseCheckRecord(bytes);
    if (!record) {
        if (why)
            *why = path + QStringLiteral(": ") + record.error().message;
        return {};
    }
    return *record;
}

QString saveCheckRecord(const QString &path, const CheckRecord &record)
{
    const QString directory = QFileInfo(path).absolutePath();
    if (!QFileInfo::exists(directory)) {
        if (!QDir().mkpath(directory))
            return QStringLiteral("cannot create %1").arg(directory);
        QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return QStringLiteral("cannot write %1: %2").arg(path, file.errorString());
    file.write(serializeCheckRecord(record));
    if (!file.commit())
        return QStringLiteral("cannot write %1: %2").arg(path, file.errorString());
    return {};
}

QDateTime nextCheckDue(const CheckRecord &record, const QDateTime &now)
{
    if (!record.lastAttempt.isValid() || record.lastAttempt > now)
        return now;
    std::chrono::hours wait = checkInterval;
    // One day after the first failure, then two, four, ... days, at most a
    // week.
    for (int failure = 1; failure < record.failures && wait < longestWait; ++failure)
        wait *= 2;
    if (wait > longestWait)
        wait = longestWait;
    return record.lastAttempt.addSecs(std::chrono::duration_cast<std::chrono::seconds>(wait).count());
}

CheckRecord afterAnswer(CheckRecord record, const LatestRelease &answer, const QDateTime &now)
{
    record.lastAttempt = now.toUTC();
    record.failures = 0;
    record.latest = answer.version;
    record.lastHandFailure = QDateTime();
    return record;
}

CheckRecord afterFailure(CheckRecord record, const QDateTime &now)
{
    record.lastAttempt = now.toUTC();
    record.failures = std::min(record.failures + 1, 1000);
    return record;
}

CheckRecord afterHandAnswer(CheckRecord record, const LatestRelease &answer, const ReleaseVersion &running, const QDateTime &now)
{
    record = afterAnswer(std::move(record), answer, now);
    if (answer.version && *answer.version > running)
        record.dismissed = std::nullopt;
    return record;
}

CheckRecord afterHandFailure(CheckRecord record, const QDateTime &now)
{
    record.lastHandFailure = now.toUTC();
    return record;
}

HandAnswer handAnswerFor(const LatestRelease &answer, const ReleaseVersion &running)
{
    HandAnswer hand;
    hand.latest = answer.version;
    hand.kind = answer.version && *answer.version > running ? HandAnswer::Kind::Newer : HandAnswer::Kind::Newest;
    return hand;
}

std::optional<HandAnswer> recentHandAnswer(const CheckRecord &record, const ReleaseVersion &running, const QDateTime &now)
{
    const auto recent = [&now](const QDateTime &time) {
        if (!time.isValid() || time > now)
            return false;
        return time.secsTo(now) < std::chrono::duration_cast<std::chrono::seconds>(handCheckReuse).count();
    };
    HandAnswer hand;
    hand.reused = true;
    // The later of the two ends is the last answer.
    if (recent(record.lastHandFailure) && (!record.lastAttempt.isValid() || record.lastHandFailure >= record.lastAttempt)) {
        hand.kind = HandAnswer::Kind::Failed;
        return hand;
    }
    if (!recent(record.lastAttempt))
        return std::nullopt;
    if (record.failures > 0) {
        hand.kind = HandAnswer::Kind::Failed;
        return hand;
    }
    hand.latest = record.latest;
    hand.kind = record.latest && *record.latest > running ? HandAnswer::Kind::Newer : HandAnswer::Kind::Newest;
    return hand;
}

std::optional<ReleaseVersion> versionToOffer(const CheckRecord &record, const ReleaseVersion &running)
{
    if (!record.latest || *record.latest <= running)
        return std::nullopt;
    if (record.dismissed && *record.latest <= *record.dismissed)
        return std::nullopt;
    return record.latest;
}

} // namespace tavern::releasecheck
