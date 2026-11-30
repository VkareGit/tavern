// SPDX-License-Identifier: GPL-3.0-or-later
#include "recording.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>
#include <memory>
#include <mutex>
#include <tuple>

#include "syntheticgame.h"

namespace tavern::test {

namespace {

QByteArray hex(const Md5 &key)
{
    return toHex(key).toLatin1();
}

QByteArray nameOf(const QByteArray &urlPath)
{
    return urlPath.mid(urlPath.lastIndexOf('/') + 1);
}

// bin/record-fixtures' cdn_url: http://<host>/<path>/<kind>/ab/cd/<name><suffix>.
QString cdnUrl(const QByteArray &host, const QByteArray &kind, const QByteArray &name, const QByteArray &suffix = {})
{
    return QString::fromLatin1("http://" + host + "/" + syntheticCdnPath + "/" + kind + "/" + name.left(2) + "/" + name.mid(2, 2) + "/" + name
                               + suffix);
}

QByteArray hostFor(const SyntheticBuild &build, const QByteArray &region)
{
    const QList<QByteArray> hosts = build.facts.cdnHosts.value(region, build.facts.cdnHosts.first());
    return hosts.first();
}

QList<QByteArray> selection(const RecordingOptions &options)
{
    return {"OSX", options.locale, "Production"};
}

// Where record-fixtures finds an encoding key: the first archive, in the CDN
// config's order, whose index lists it.
// (Keys are hex: the engine gives Md5 no hash function.)
QHash<QByteArray, QByteArray> locations(const SyntheticBuild &build)
{
    QHash<QByteArray, QByteArray> where;
    for (const Md5 &archive : build.archiveList)
        for (const Md5 &key : build.facts.indexes.value(hex(archive)).keys)
            if (!where.contains(hex(key)))
                where.insert(hex(key), hex(archive));
    return where;
}

QJsonArray keyEntry(const Md5 &key, quint64 size, quint64 offset)
{
    return QJsonArray{QString::fromLatin1(hex(key)), qint64(size), qint64(offset)};
}

QJsonObject indexNumbers(const SyntheticIndexFacts &facts)
{
    return QJsonObject{
        {"bytes", qint64(facts.bytes)},
        {"blocks", qint64(facts.blocks)},
        {"entries", qint64(facts.entries)},
        {"toc_checksum", QString::fromLatin1(facts.tocChecksum)},
        {"footer_checksum", QString::fromLatin1(facts.footerChecksum)},
        {"first", keyEntry(facts.firstKey, facts.firstSize, facts.firstOffset)},
        {"last", keyEntry(facts.lastKey, facts.lastSize, facts.lastOffset)},
    };
}

QJsonArray strings(const QList<QByteArray> &list)
{
    QJsonArray array;
    for (const QByteArray &item : list)
        array.append(QString::fromLatin1(item));
    return array;
}

void writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(data) != data.size() || !file.flush())
        qFatal("synthetic build: cannot write %s: %s", qPrintable(path), qPrintable(file.errorString()));
}

} // namespace

QList<RecordedSample> recordedSamples(const SyntheticBuild &build, const RecordingOptions &options)
{
    const QList<QByteArray> tags = selection(options);
    // (size, path, content key) of every selected file, sorted as Python
    // sorts the tuples.
    QList<std::tuple<quint64, QByteArray, Md5>> files;
    for (const SyntheticFile &file : build.files)
        if (hasTags(file, tags))
            files.append({quint64(file.content.size()), file.path, md5Of(file.content)});
    std::sort(files.begin(), files.end());
    const QHash<QByteArray, QByteArray> where = locations(build);
    QList<RecordedSample> samples;
    QSet<QByteArray> especs;
    bool looseDone = false;
    for (const auto &[size, path, contentKey] : std::as_const(files)) {
        const SyntheticObject object = build.objects.value(toHex(contentKey));
        if (where.contains(hex(object.encodingKey)) && !especs.contains(object.espec)) {
            especs.insert(object.espec);
            const QByteArray archive = where.value(hex(object.encodingKey));
            samples.append({QString::fromLatin1(archive + ".index"), "selected archive index", path, object});
            const quint64 last = object.offset + object.encodedSize - 1;
            samples.append({QString::fromLatin1(archive + "." + QByteArray::number(object.offset) + "-" + QByteArray::number(last) + ".range"),
                            "selected archive range", path, object});
        } else if (!where.contains(hex(object.encodingKey)) && !looseDone) {
            looseDone = true;
            samples.append({QString::fromLatin1(hex(object.encodingKey) + ".loose"), "selected loose object", path, object});
        }
    }
    return samples;
}

QString writeRecording(const SyntheticBuild &build, const QString &root, const RecordingOptions &options)
{
    const QString directory = QDir(root).filePath(build.versionsName + QLatin1Char('-') + QString::fromLatin1(options.region));
    if (!QDir().mkpath(directory))
        qFatal("synthetic build: cannot make %s", qPrintable(directory));
    const QByteArray host = hostFor(build, options.region);
    QJsonArray records;
    const auto keep = [&](const QString &name, const QString &url, const QByteArray &role, const QByteArray &data, QJsonObject extra = {}) {
        writeFile(QDir(directory).filePath(name), data);
        extra.insert("file", name);
        extra.insert("role", QString::fromLatin1(role));
        extra.insert("url", url);
        extra.insert("size", qint64(data.size()));
        extra.insert("md5", QString::fromLatin1(hex(md5Of(data))));
        extra.insert("sha256", QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()));
        records.append(extra);
    };
    const QString service = QString::fromLatin1(options.patchService);
    keep(QStringLiteral("versions"), service + QStringLiteral("/versions"), "versions", build.facts.versionsTable);
    keep(QStringLiteral("cdns"), service + QStringLiteral("/cdns"), "cdns", build.facts.cdnsTable);
    const auto config = [&](const Md5 &key, const char *suffix, const QByteArray &role) {
        const QByteArray body = build.whole.value("/" + QByteArray(syntheticCdnPath) + "/config/" + hex(key).left(2) + "/" + hex(key).mid(2, 2)
                                                  + "/" + hex(key));
        keep(QString::fromLatin1(hex(key) + suffix), cdnUrl(host, "config", hex(key)), role, body);
    };
    config(build.buildConfig, ".buildconfig", "build config");
    config(build.cdnConfig, ".cdnconfig", "CDN config");
    const auto dataFile = [&](const Md5 &key, const QByteArray &suffix = {}) {
        return build.whole.value("/" + QByteArray(syntheticCdnPath) + "/data/" + hex(key).left(2) + "/" + hex(key).mid(2, 2) + "/" + hex(key)
                                 + suffix);
    };
    keep(QString::fromLatin1(hex(build.encodingKey) + ".encoding"), cdnUrl(host, "data", hex(build.encodingKey)), "encoding table",
         dataFile(build.encodingKey));
    keep(QString::fromLatin1(hex(build.installKey) + ".install"), cdnUrl(host, "data", hex(build.installKey)), "install manifest",
         dataFile(build.installKey));
    const Md5 first = build.archiveList.first();
    keep(QString::fromLatin1(hex(first) + ".index"), cdnUrl(host, "data", hex(first), ".index"), "archive index", dataFile(first, ".index"));

    for (const RecordedSample &sample : recordedSamples(build, options)) {
        QJsonObject about{{"for_path", QString::fromUtf8(sample.forPath)},
                          {"content_key", QString::fromLatin1(hex(sample.object.contentKey))},
                          {"encoding_key", QString::fromLatin1(hex(sample.object.encodingKey))},
                          {"content_size", qint64(sample.object.contentSize)}};
        if (sample.role == "selected archive index") {
            const QByteArray archive = sample.file.left(32).toLatin1();
            keep(sample.file, cdnUrl(host, "data", archive, ".index"), sample.role, dataFile(*md5FromHex(QString::fromLatin1(archive)), ".index"),
                 about);
        } else if (sample.role == "selected archive range") {
            const QByteArray archive = nameOf(sample.object.path);
            const QByteArray body = build.archives.value(sample.object.path);
            const quint64 last = sample.object.offset + sample.object.encodedSize - 1;
            about.insert("range", QStringLiteral("bytes=%1-%2").arg(sample.object.offset).arg(last));
            about.insert("espec", QString::fromLatin1(sample.object.espec));
            about.insert("content_range", QStringLiteral("bytes %1-%2/%3").arg(sample.object.offset).arg(last).arg(body.size()));
            keep(sample.file, cdnUrl(host, "data", archive), sample.role, body.mid(qsizetype(sample.object.offset), qsizetype(sample.object.encodedSize)),
                 about);
        } else {
            about.insert("espec", QString::fromLatin1(sample.object.espec));
            keep(sample.file, cdnUrl(host, "data", hex(sample.object.encodingKey)), sample.role, sample.object.encoded, about);
        }
    }
    if (options.withFileIndex && build.fileIndex)
        keep(QString::fromLatin1(hex(*build.fileIndex) + ".index"), cdnUrl(host, "data", hex(*build.fileIndex), ".index"), "loose object index",
             dataFile(*build.fileIndex, ".index"));

    const QJsonObject index{
        {"product", "hsb"},
        {"region", QString::fromLatin1(options.region)},
        {"version", build.versionsName},
        {"build_id", QString::number(build.buildId)},
        {"cdn_host", QString::fromLatin1(host)},
        {"cdn_path", QString::fromLatin1(syntheticCdnPath)},
        // Fixed, so the same seed writes the same bytes.
        {"recorded_at", "2000-01-01T00:00:00Z"},
        {"generated_by", QString::fromLatin1(syntheticGenerator)},
        {"files", records},
    };
    writeFile(QDir(directory).filePath(QStringLiteral("index.json")), QJsonDocument(index).toJson());
    writeFile(QDir(directory).filePath(QStringLiteral("expected.json")), QJsonDocument(expectedFacts(build, options)).toJson());
    return directory;
}

QJsonObject expectedFacts(const SyntheticBuild &build, const RecordingOptions &options)
{
    const SyntheticFacts &facts = build.facts;
    QJsonObject expected;
    expected.insert("generated_by", QString::fromLatin1(syntheticGenerator));
    expected.insert("build", build.versionsName + QLatin1Char('-') + QString::fromLatin1(options.region));
    expected.insert("region", QString::fromLatin1(options.region));
    expected.insert("version", build.versionsName);
    expected.insert("build_id", qint64(build.buildId));
    expected.insert("build_config", QString::fromLatin1(hex(build.buildConfig)));
    expected.insert("cdn_config", QString::fromLatin1(hex(build.cdnConfig)));
    expected.insert("versions_bytes", qint64(facts.versionsTable.size()));
    expected.insert("versions_rows", qint64(facts.versionsRows));
    expected.insert("versions_seqn", qint64(facts.versionsSeqn));
    expected.insert("cdns_bytes", qint64(facts.cdnsTable.size()));
    expected.insert("cdns_rows", qint64(facts.cdnsRows));
    expected.insert("cdns_seqn", qint64(facts.cdnsSeqn));
    expected.insert("cdn_hosts", strings(facts.cdnHosts.value(options.region)));
    expected.insert("cdn_path", QString::fromLatin1(syntheticCdnPath));
    expected.insert("cdn_config_path", QString::fromLatin1(facts.cdnConfigPath));
    expected.insert("build_config_fields", qint64(facts.buildConfigFields));
    expected.insert("cdn_config_fields", qint64(facts.cdnConfigFields));
    expected.insert("archives", qint64(build.archiveList.size()));
    const SyntheticIndexFacts firstIndex = facts.indexes.value(hex(build.archiveList.first()));
    expected.insert("first_archive_index_listed", qint64(firstIndex.bytes));
    expected.insert("first_archive_index_bytes", qint64(firstIndex.bytes));
    expected.insert("last_archive", QString::fromLatin1(hex(build.archiveList.last())));
    expected.insert("patch_archives", qint64(facts.patchArchives.size()));
    expected.insert("archive_group", strings(facts.archiveGroup));
    expected.insert("file_index", build.fileIndex ? strings({hex(*build.fileIndex)}) : QJsonArray());
    expected.insert("file_index_size",
                    build.fileIndex ? strings({QByteArray::number(facts.indexes.value(hex(*build.fileIndex)).bytes)}) : QJsonArray());
    expected.insert("build_uid", strings(facts.buildUid));
    expected.insert("encoding_bytes", qint64(facts.encodingBytes));
    expected.insert("encoding_blte_modes", facts.encodingModes);
    expected.insert("install_bytes", qint64(facts.installBytes));
    expected.insert("install_blte_modes", facts.installModes);
    expected.insert("encoding",
                    QJsonObject{
                        {"content_page_kib", 4},
                        {"encoded_page_kib", 4},
                        {"content_pages", qint64(facts.contentPages)},
                        {"encoded_pages", qint64(facts.encodedPages)},
                        {"espec_block_bytes", qint64(facts.especBlockBytes)},
                        {"especs", qint64(facts.especs.size())},
                        {"file_espec", QString::fromLatin1(facts.tableEspec)},
                        {"content_keys", qint64(facts.contentKeys)},
                        {"encoded_keys", qint64(facts.encodedKeys)},
                        {"most_encoding_keys_per_content", 1},
                        {"content_key_min", QString::fromLatin1(hex(facts.contentKeyMin))},
                        {"content_key_max", QString::fromLatin1(hex(facts.contentKeyMax))},
                        {"encoded_key_min", QString::fromLatin1(hex(facts.encodedKeyMin))},
                        {"encoded_key_max", QString::fromLatin1(hex(facts.encodedKeyMax))},
                    });

    // The selection, from the tags the files were given.
    const QList<QByteArray> tags = selection(options);
    qsizetype selected = 0;
    quint64 selectedBytes = 0;
    QSet<QByteArray> keys;
    for (const SyntheticFile &file : build.files)
        if (hasTags(file, tags)) {
            ++selected;
            selectedBytes += quint64(file.content.size());
            keys.insert(hex(md5Of(file.content)));
        }
    QJsonArray groups;
    for (const QByteArray &tag : tags)
        for (const SyntheticTag &known : build.tags)
            if (known.name == tag)
                groups.append(known.type);
    expected.insert("install", QJsonObject{
                                   {"tags", qint64(build.tags.size())},
                                   {"entries", qint64(build.files.size())},
                                   {"entries_start", qint64(facts.entriesStart)},
                                   {"selection_tags", strings(tags)},
                                   {"selection_tag_groups", groups},
                                   {"selection_mask_bits", qint64(selected)},
                                   {"selected_files", qint64(selected)},
                                   {"selected_unique_content_keys", qint64(keys.size())},
                                   {"selected_bytes", qint64(selectedBytes)},
                               });

    // Every index the recording holds, and the recorded objects.
    QSet<QByteArray> encoded{hex(build.installKey)};
    for (const SyntheticObject &object : build.objects)
        encoded.insert(hex(object.encodingKey));
    QJsonObject indexes;
    QJsonObject first = indexNumbers(firstIndex);
    qsizetype known = 0;
    for (const Md5 &key : firstIndex.keys)
        known += encoded.contains(hex(key)) ? 1 : 0;
    first.insert("keys_in_encoding_table", qint64(known));
    indexes.insert(QString::fromLatin1(hex(build.archiveList.first()) + ".index"), first);
    QJsonObject objects;
    for (const RecordedSample &sample : recordedSamples(build, options)) {
        if (sample.role == "selected archive index") {
            if (!indexes.contains(sample.file))
                indexes.insert(sample.file, indexNumbers(facts.indexes.value(sample.file.left(32).toLatin1())));
            continue;
        }
        objects.insert(sample.file, QJsonObject{
                                        {"for_path", QString::fromUtf8(sample.forPath)},
                                        {"decoded_bytes", qint64(sample.object.contentSize)},
                                        {"decoded_md5", QString::fromLatin1(hex(sample.object.contentKey))},
                                        {"blte_modes", sample.object.modes},
                                        {"espec", QString::fromLatin1(sample.object.espec)},
                                    });
    }
    expected.insert("archive_indexes", indexes);
    expected.insert("objects", objects);
    if (options.withFileIndex && build.fileIndex)
        expected.insert("loose_object_index", indexNumbers(facts.indexes.value(hex(*build.fileIndex))));
    return expected;
}

namespace {

struct StandardRecording {
    std::unique_ptr<QTemporaryDir> root;
    QString base, update;
};

const StandardRecording &standard()
{
    static std::mutex lock;
    static StandardRecording recording;
    const std::lock_guard guard(lock);
    if (!recording.root) {
        recording.root = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/tavern-synthetic-XXXXXX"));
        if (!recording.root->isValid())
            qFatal("synthetic build: cannot make a temporary directory");
        const StandardBuilds &builds = standardBuilds();
        recording.base = writeRecording(builds.base, recording.root->path());
        recording.update = writeRecording(builds.update, recording.root->path());
    }
    return recording;
}

} // namespace

QString standardRecording()
{
    return standard().base;
}

QString standardRecordingRoot()
{
    return standard().root->path();
}

QString standardUpdateRecording()
{
    return standard().update;
}

} // namespace tavern::test
