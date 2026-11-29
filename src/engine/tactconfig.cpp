// SPDX-License-Identifier: GPL-3.0-or-later
#include "tactconfig.h"

#include <QSet>

#include "textfields.h"

namespace tavern {

Result<QStringList> ConfigFile::values(QAnyStringView name) const
{
    const QString key = name.toString();
    if (m_duplicates.contains(key))
        return makeError(ErrorKind::Ambiguous, QStringLiteral("the field '%1' is given more than once").arg(key));
    const auto found = m_fields.constFind(key);
    if (found == m_fields.cend())
        return makeError(ErrorKind::NotFound, QStringLiteral("the field '%1' is missing").arg(key));
    return *found;
}

bool ConfigFile::contains(QAnyStringView name) const
{
    return m_fields.contains(name.toString());
}

Result<ConfigFile> parseConfig(QByteArrayView data)
{
    const auto text = decodeText(data, QLatin1StringView("config file"));
    if (!text)
        return text.error();
    ConfigFile config;
    const QList<QStringView> lines = splitLines(*text);
    for (qsizetype index = 0; index < lines.size(); ++index) {
        const QStringView line = lines.at(index);
        const QStringView trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(u'#'))
            continue;
        const qsizetype equals = line.indexOf(u'=');
        if (equals < 0)
            return makeError(ErrorKind::Malformed, QStringLiteral("config line %1 has no '='").arg(index + 1));
        const QString name = line.first(equals).trimmed().toString();
        if (name.isEmpty())
            return makeError(ErrorKind::Malformed, QStringLiteral("config line %1 has no field name").arg(index + 1));
        QStringList values = line.sliced(equals + 1).toString().simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (config.m_fields.contains(name))
            config.m_duplicates.insert(name);
        else
            config.m_fields.insert(name, std::move(values));
    }
    return config;
}

Status verifyConfigName(QByteArrayView body, const Md5 &name)
{
    const Md5 actual = md5Of(body);
    if (actual != name)
        return makeError(ErrorKind::Mismatch, QStringLiteral("the config's MD5 is %1, not its name %2")
                                                  .arg(toHex(actual), toHex(name)));
    return {};
}

namespace {

// Typed access to the fields of one config file; every error names the
// field it is about.
class Fields {
public:
    explicit Fields(const ConfigFile &config) : m_config(config) {}

    bool has(QLatin1StringView name) const { return m_config.contains(name); }

    Result<QStringList> values(QLatin1StringView name) const { return m_config.values(name); }

    Result<QList<Md5>> keys(QLatin1StringView name) const
    {
        const auto words = values(name);
        if (!words)
            return words.error();
        QList<Md5> keys;
        keys.reserve(words->size());
        for (const QString &word : *words) {
            const auto key = md5FromHex(word);
            if (!key)
                return makeError(ErrorKind::Malformed, QStringLiteral("the field '%1' holds '%2', which is not a key")
                                                           .arg(name, word.left(64)));
            keys.append(*key);
        }
        return keys;
    }

    Result<QList<quint64>> sizes(QLatin1StringView name) const
    {
        const auto words = values(name);
        if (!words)
            return words.error();
        QList<quint64> sizes;
        sizes.reserve(words->size());
        for (const QString &word : *words) {
            // parseDecimal refuses a sign and overflow, which is what the card
            // asks for: no negative and no overflowing size.
            const auto size = parseDecimal(word);
            if (!size)
                return makeError(ErrorKind::Malformed, QStringLiteral("the field '%1' holds '%2', which is not a size")
                                                           .arg(name, word.left(64)));
            sizes.append(*size);
        }
        return sizes;
    }

    // A field that holds exactly one key, if present.
    Result<std::optional<Md5>> optionalKey(QLatin1StringView name) const
    {
        if (!has(name))
            return std::optional<Md5>();
        const auto list = keys(name);
        if (!list)
            return list.error();
        if (list->size() != 1)
            return count(name, 1, list->size());
        return std::optional<Md5>(list->first());
    }

    Result<std::optional<quint64>> optionalSize(QLatin1StringView name) const
    {
        if (!has(name))
            return std::optional<quint64>();
        const auto list = sizes(name);
        if (!list)
            return list.error();
        if (list->size() != 1)
            return count(name, 1, list->size());
        return std::optional<quint64>(list->first());
    }

    Result<QList<Md5>> optionalKeys(QLatin1StringView name) const
    {
        return has(name) ? keys(name) : Result<QList<Md5>>(QList<Md5>());
    }

    Result<QList<quint64>> optionalSizes(QLatin1StringView name) const
    {
        return has(name) ? sizes(name) : Result<QList<quint64>>(QList<quint64>());
    }

    Result<QString> optionalText(QLatin1StringView name) const
    {
        if (!has(name))
            return QString();
        const auto words = values(name);
        if (!words)
            return words.error();
        return words->join(QLatin1Char(' '));
    }

    static Error count(QLatin1StringView name, qsizetype expected, qsizetype actual)
    {
        return makeError(ErrorKind::Malformed,
                         QStringLiteral("the field '%1' has %2 values, expected %3").arg(name).arg(actual).arg(expected));
    }

private:
    const ConfigFile &m_config;
};

// Assigns a Result's value or returns its error from the enclosing function.
// A macro because the early return has to leave the caller, and this keeps
// the field-by-field readers below one line per field.
#define TAVERN_TRY_ASSIGN(target, expression)                                                                     \
    do {                                                                                                         \
        auto tavernResult = (expression);                                                                        \
        if (!tavernResult)                                                                                       \
            return tavernResult.error();                                                                         \
        (target) = std::move(tavernResult).value();                                                              \
    } while (false)

Error wrongCount(QLatin1StringView name, qsizetype expected, qsizetype actual)
{
    return Fields::count(name, expected, actual);
}

Result<BuildConfig> readBuildFields(const Fields &fields)
{
    BuildConfig build;

    QList<Md5> encoding;
    TAVERN_TRY_ASSIGN(encoding, fields.keys(QLatin1StringView("encoding")));
    if (encoding.size() == 1)
        return makeError(ErrorKind::Unsupported,
                         QStringLiteral("'encoding' has no encoding key, so the encoding table cannot be fetched"));
    if (encoding.size() != 2)
        return wrongCount(QLatin1StringView("encoding"), 2, encoding.size());
    build.encoding = KeyPair{encoding.at(0), encoding.at(1)};

    QList<quint64> encodingSize;
    TAVERN_TRY_ASSIGN(encodingSize, fields.sizes(QLatin1StringView("encoding-size")));
    if (encodingSize.size() != 2)
        return wrongCount(QLatin1StringView("encoding-size"), 2, encodingSize.size());
    build.encodingDecodedSize = encodingSize.at(0);
    build.encodingEncodedSize = encodingSize.at(1);

    QList<Md5> install;
    TAVERN_TRY_ASSIGN(install, fields.keys(QLatin1StringView("install")));
    if (install.size() != 1 && install.size() != 2)
        return wrongCount(QLatin1StringView("install"), 2, install.size());
    build.installContentKey = install.at(0);
    if (install.size() == 2)
        build.installEncodingKey = install.at(1);
    QList<quint64> installSize;
    TAVERN_TRY_ASSIGN(installSize, fields.optionalSizes(QLatin1StringView("install-size")));
    if (fields.has(QLatin1StringView("install-size"))) {
        if (installSize.size() != install.size())
            return wrongCount(QLatin1StringView("install-size"), install.size(), installSize.size());
        build.installDecodedSize = installSize.at(0);
        if (installSize.size() == 2)
            build.installEncodedSize = installSize.at(1);
    }

    TAVERN_TRY_ASSIGN(build.root, fields.optionalKey(QLatin1StringView("root")));
    TAVERN_TRY_ASSIGN(build.buildUid, fields.optionalText(QLatin1StringView("build-uid")));
    TAVERN_TRY_ASSIGN(build.buildName, fields.optionalText(QLatin1StringView("build-name")));
    TAVERN_TRY_ASSIGN(build.buildProduct, fields.optionalText(QLatin1StringView("build-product")));
    return build;
}

} // namespace

Result<BuildConfig> parseBuildConfig(QByteArrayView data)
{
    const auto config = parseConfig(data);
    if (!config)
        return config.error().within(QStringLiteral("build config"));
    auto build = readBuildFields(Fields(*config));
    if (!build)
        return build.error().within(QStringLiteral("build config"));
    return build;
}

namespace {

Result<CdnConfig> readCdnFields(const Fields &fields)
{
    CdnConfig cdn;
    TAVERN_TRY_ASSIGN(cdn.archives, fields.keys(QLatin1StringView("archives")));
    TAVERN_TRY_ASSIGN(cdn.archiveIndexSizes, fields.optionalSizes(QLatin1StringView("archives-index-size")));
    TAVERN_TRY_ASSIGN(cdn.archiveGroup, fields.optionalKey(QLatin1StringView("archive-group")));
    TAVERN_TRY_ASSIGN(cdn.fileIndex, fields.optionalKey(QLatin1StringView("file-index")));
    TAVERN_TRY_ASSIGN(cdn.fileIndexSize, fields.optionalSize(QLatin1StringView("file-index-size")));
    TAVERN_TRY_ASSIGN(cdn.patchArchives, fields.optionalKeys(QLatin1StringView("patch-archives")));
    TAVERN_TRY_ASSIGN(cdn.patchArchiveIndexSizes, fields.optionalSizes(QLatin1StringView("patch-archives-index-size")));
    TAVERN_TRY_ASSIGN(cdn.patchArchiveGroup, fields.optionalKey(QLatin1StringView("patch-archive-group")));
    TAVERN_TRY_ASSIGN(cdn.patchFileIndex, fields.optionalKey(QLatin1StringView("patch-file-index")));
    TAVERN_TRY_ASSIGN(cdn.patchFileIndexSize, fields.optionalSize(QLatin1StringView("patch-file-index-size")));
    // An archive listed twice would be fetched and held twice (task 67,
    // review draft 50); Blizzard's configs list each once.
    QSet<QString> seen;
    for (const Md5 &archive : std::as_const(cdn.archives)) {
        const QString hex = toHex(archive);
        if (seen.contains(hex))
            return makeError(ErrorKind::Ambiguous, QStringLiteral("the field 'archives' lists %1 twice").arg(hex));
        seen.insert(hex);
    }
    return cdn;
}

} // namespace

Result<CdnConfig> parseCdnConfig(QByteArrayView data)
{
    const auto config = parseConfig(data);
    if (!config)
        return config.error().within(QStringLiteral("CDN config"));
    auto cdn = readCdnFields(Fields(*config));
    if (!cdn)
        return cdn.error().within(QStringLiteral("CDN config"));
    return cdn;
}

Result<BuildConfig> readBuildConfig(QByteArrayView body, const Md5 &name)
{
    const Status verified = verifyConfigName(body, name);
    if (!verified)
        return verified.error().within(QStringLiteral("build config"));
    return parseBuildConfig(body);
}

Result<CdnConfig> readCdnConfig(QByteArrayView body, const Md5 &name)
{
    const Status verified = verifyConfigName(body, name);
    if (!verified)
        return verified.error().within(QStringLiteral("CDN config"));
    return parseCdnConfig(body);
}

#undef TAVERN_TRY_ASSIGN

} // namespace tavern
