// SPDX-License-Identifier: GPL-3.0-or-later
#include "versionservice.h"

#include "textfields.h"

namespace tavern {

namespace {

// A table together with the one row the caller asked for, so the field
// readers below can say which column of which row went wrong.
class RowReader {
public:
    RowReader(const BpsvTable &table, const QStringList &row, QLatin1StringView tableName)
        : m_table(table), m_row(row), m_tableName(tableName)
    {
    }

    // The cell of column `name`, which must exist and have `type`. The
    // width is checked too for HEX keys, so a HEX:8 column cannot pass as an
    // MD5.
    Result<QString> cell(QLatin1StringView name, BpsvType type, int hexWidth = 0) const
    {
        const auto index = m_table.columnIndex(name);
        if (!index)
            return makeError(ErrorKind::Malformed, QStringLiteral("%1 has no column %2").arg(m_tableName, name));
        const BpsvColumn &column = m_table.columns.at(*index);
        if (column.type != type || (type == BpsvType::Hex && column.width != hexWidth))
            return makeError(ErrorKind::Malformed,
                             QStringLiteral("%1 column %2 has an unexpected type").arg(m_tableName, name));
        return m_row.at(*index);
    }

    bool has(QLatin1StringView name) const { return m_table.columnIndex(name).has_value(); }

    Result<QString> requiredText(QLatin1StringView name) const
    {
        auto text = cell(name, BpsvType::String);
        if (text && text->isEmpty())
            return empty(name);
        return text;
    }

    Result<Md5> requiredKey(QLatin1StringView name) const
    {
        const auto text = cell(name, BpsvType::Hex, 16);
        if (!text)
            return text.error();
        if (text->isEmpty())
            return empty(name);
        // parseBpsv has checked the digits and the length already.
        const auto key = md5FromHex(*text);
        if (!key)
            return makeError(ErrorKind::Malformed, QStringLiteral("%1 %2 is not a key").arg(m_tableName, name));
        return *key;
    }

    // An optional key: a missing column and an empty cell both mean "none".
    Result<std::optional<Md5>> optionalKey(QLatin1StringView name) const
    {
        if (!has(name))
            return std::optional<Md5>();
        const auto text = cell(name, BpsvType::Hex, 16);
        if (!text)
            return text.error();
        if (text->isEmpty())
            return std::optional<Md5>();
        const auto key = md5FromHex(*text);
        if (!key)
            return makeError(ErrorKind::Malformed, QStringLiteral("%1 %2 is not a key").arg(m_tableName, name));
        return std::optional<Md5>(*key);
    }

private:
    Error empty(QLatin1StringView name) const
    {
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 has an empty %2 for the region").arg(m_tableName, name));
    }

    const BpsvTable &m_table;
    const QStringList &m_row;
    QLatin1StringView m_tableName;
};

// The one row whose `keyColumn` is exactly `region`. The tables have
// different sets of names (12 rows in versions, 5 in cdns in the
// recording), so rows are matched by name, never by position.
Result<const QStringList *> findRow(const BpsvTable &table, QLatin1StringView keyColumn, QStringView region,
                                    QLatin1StringView tableName)
{
    const auto index = table.columnIndex(keyColumn);
    if (!index)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 has no column %2").arg(tableName, keyColumn));
    if (table.columns.at(*index).type != BpsvType::String)
        return makeError(ErrorKind::Malformed, QStringLiteral("%1 column %2 is not a string").arg(tableName, keyColumn));
    const QStringList *found = nullptr;
    for (const QStringList &row : table.rows) {
        if (row.at(*index) != region)
            continue;
        if (found)
            return makeError(ErrorKind::Ambiguous,
                             QStringLiteral("%1 lists the region '%2' more than once").arg(tableName, region));
        found = &row;
    }
    if (!found)
        return makeError(ErrorKind::NotFound, QStringLiteral("%1 has no row for the region '%2'").arg(tableName, region));
    return found;
}

QStringList splitWords(const QString &text)
{
    return text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

} // namespace

Result<VersionRecord> findVersion(const BpsvTable &versions, QStringView region)
{
    const QLatin1StringView tableName("versions");
    const auto row = findRow(versions, QLatin1StringView("Region"), region, tableName);
    if (!row)
        return row.error();
    const RowReader reader(versions, **row, tableName);

    VersionRecord record;
    record.region = region.toString();
    const auto buildConfig = reader.requiredKey(QLatin1StringView("BuildConfig"));
    if (!buildConfig)
        return buildConfig.error();
    record.buildConfig = *buildConfig;
    const auto cdnConfig = reader.requiredKey(QLatin1StringView("CDNConfig"));
    if (!cdnConfig)
        return cdnConfig.error();
    record.cdnConfig = *cdnConfig;

    const auto buildId = reader.cell(QLatin1StringView("BuildId"), BpsvType::Dec);
    if (!buildId)
        return buildId.error();
    // DEC:4 in the recording; whatever width the header claims, the value
    // must fit the 32 bits a build id has.
    const auto id = parseDecimal(*buildId, std::numeric_limits<quint32>::max());
    if (!id)
        return makeError(ErrorKind::Malformed, QStringLiteral("versions has no valid BuildId for the region"));
    record.buildId = static_cast<quint32>(*id);

    const auto name = reader.requiredText(QLatin1StringView("VersionsName"));
    if (!name)
        return name.error();
    record.versionsName = *name;

    const auto keyRing = reader.optionalKey(QLatin1StringView("KeyRing"));
    if (!keyRing)
        return keyRing.error();
    record.keyRing = *keyRing;
    const auto productConfig = reader.optionalKey(QLatin1StringView("ProductConfig"));
    if (!productConfig)
        return productConfig.error();
    record.productConfig = *productConfig;
    return record;
}

Result<CdnRecord> findCdn(const BpsvTable &cdns, QStringView region)
{
    const QLatin1StringView tableName("cdns");
    const auto row = findRow(cdns, QLatin1StringView("Name"), region, tableName);
    if (!row)
        return row.error();
    const RowReader reader(cdns, **row, tableName);

    CdnRecord record;
    record.name = region.toString();
    const auto path = reader.requiredText(QLatin1StringView("Path"));
    if (!path)
        return path.error();
    if (!isValidCdnPath(*path))
        return makeError(ErrorKind::Malformed, QStringLiteral("cdns Path '%1' is not a safe path").arg(path->left(64)));
    record.path = *path;

    const auto hosts = reader.requiredText(QLatin1StringView("Hosts"));
    if (!hosts)
        return hosts.error();
    // The hosts are separated by white space (https://wowdev.wiki/TACT); the recording
    // uses single spaces. Tabs and other white space are split too.
    record.hosts = hosts->simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (record.hosts.isEmpty())
        return makeError(ErrorKind::Malformed, QStringLiteral("cdns lists no host for the region"));
    for (const QString &host : std::as_const(record.hosts)) {
        if (!isValidHost(host))
            return makeError(ErrorKind::Malformed, QStringLiteral("cdns host '%1' is not a host name").arg(host.left(64)));
    }

    if (reader.has(QLatin1StringView("Servers"))) {
        const auto servers = reader.cell(QLatin1StringView("Servers"), BpsvType::String);
        if (!servers)
            return servers.error();
        record.servers = splitWords(servers->simplified());
    }
    if (reader.has(QLatin1StringView("ConfigPath"))) {
        const auto configPath = reader.cell(QLatin1StringView("ConfigPath"), BpsvType::String);
        if (!configPath)
            return configPath.error();
        if (!configPath->isEmpty() && !isValidCdnPath(*configPath))
            return makeError(ErrorKind::Malformed, QStringLiteral("cdns ConfigPath is not a safe path"));
        record.configPath = *configPath;
    }
    return record;
}

} // namespace tavern
